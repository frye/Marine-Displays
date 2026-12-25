// tank_display.cpp — Tanks screen.
//
//   Main view:   one column per configured tank, as wide as fits (1-6). The %
//                sits above; a fluid icon, the name and volume below. Dashed
//                lines inside the tank mark the warning level (orange from there)
//                and the full or empty level (red). Stale values stay visible
//                with a grey fill and a warning.
//   Detail view: tap a column. Small tank with % and volume on the left, the
//                last 24 hours on the right. Tap anywhere, or wait 60 s, to go back.

#include "psram_alloc.h"
#include "tank_display.h"
#include "tank_data.h"
#include "tank_icons.h"
#include "signalk_config.h"   // NUM_SCREENS
#include "screen_config_c_api.h"
#include "unit_convert.h"
#include "ui.h"
#include <Arduino.h>
#include <math.h>

// ─── Geometry ───────────────────────────────────────────────────────────────
#define COL_Y          80
#define COL_H         290
#define ICON_SIZE      32
#define DET_TANK_X     30
#define DET_TANK_Y     90
#define DET_TANK_W    110
#define DET_TANK_H    300
#define DET_CHART_X   165
#define DET_CHART_W   295
#define DETAIL_TIMEOUT_MS   60000UL
#define DETAIL_CHART_MS     60000UL
#define UPDATE_MS             250UL
#define TAP_SLOP_PX            15
#define TAP_BOUNCE_MS          40
#define TAP_GUARD_MS          300   // no taps right after the detail view opens or closes
#define TAP_AFTER_DRAG_MS     150   // a touch this soon after a drag is still that drag

// ─── Colours ────────────────────────────────────────────────────────────────
#define COL_STALE      lv_color_hex(0x555555)
#define COL_STALE_WARN lv_color_hex(0xFFD60A)
#define COL_FRAME_BG   lv_color_hex(0x111111)
#define COL_FRAME      lv_color_hex(0x444444)
#define COL_TEXT_DIM   lv_color_hex(0xAAAAAA)

#define ROLE_DETAIL 0xFF

enum TankState : int8_t { ST_NONE = -1, ST_STALE, ST_OK, ST_WARN, ST_ALARM };

typedef struct {
    int slot;
    int x, w;
    lv_obj_t *frame, *fill, *line, *aline, *pct, *icon, *name, *vol, *badge, *hit, *warning;
    lv_point_t line_pts[2], aline_pts[2];
    int last_fill_px;        // -1 = not drawn yet
    int8_t last_state;
    char last_pct[8], last_vol[24];
} TankCol;

typedef struct {
    lv_obj_t* bg;
    lv_obj_t* banner;
    const char* banner_text;
    lv_obj_t* swipe;         // the screen's swipe overlay
    TankCol col[TANK_SLOTS];
    TankPalette palette;
    int ncol;
    uint32_t last_update;
    lv_point_t press_pt;
    bool tap_down;           // a finger is on the glass (bounce included)
    bool tap_pending;        // released; acted on once it stays released
    bool tap_moved;          // moved, or started inside the guard: not a tap
    int tap_role;            // column the touch started on, or ROLE_DETAIL
    uint32_t last_release;
    uint32_t tap_guard_until; // see TAP_GUARD_MS
    uint32_t drag_end;       // last release of a touch that moved, see TAP_AFTER_DRAG_MS
    // Detail view
    lv_obj_t *det, *det_fill, *det_line, *det_aline, *det_cline, *det_caline, *det_pct, *det_vol, *det_chart;
    lv_obj_t *det_banner, *det_warning;
    const char* det_banner_text;
    lv_chart_series_t* det_ser;
    lv_point_t det_line_pts[2], det_aline_pts[2], det_cline_pts[2], det_caline_pts[2];
    int det_col;
    bool det_close;          // close on the next update (not inside the event)
    int det_open_col;        // open on the next update, -1 = none
    uint32_t det_opened, det_chart_ms, det_reset_id;
    int det_last_fill_px;
    int8_t det_last_state;
    lv_coord_t det_last_live_point;
    bool det_live_point_set;
    char det_last_pct[8], det_last_vol[24];
} TankScreen;

static TankScreen* t = psram_array<TankScreen>(NUM_SCREENS);

// ─── Helpers ────────────────────────────────────────────────────────────────
static lv_obj_t* screen_obj(int n) {
    switch (n) {
        case 0: return ui_Screen1;  case 1: return ui_Screen2;
        case 2: return ui_Screen3;  case 3: return ui_Screen4;
        case 4: return ui_Screen5;  default: return NULL;
    }
}

static lv_color_t parse_color(const char* hex, lv_color_t fallback) {
    if (!hex || hex[0] != '#') return fallback;
    unsigned int r, g, b;
    if (sscanf(hex, "#%02x%02x%02x", &r, &g, &b) == 3)
        return lv_color_make((uint8_t)r, (uint8_t)g, (uint8_t)b);
    return fallback;
}

static lv_obj_t* make_box(lv_obj_t* parent, int x, int y, int w, int h, lv_color_t bg,
                          int radius, int border, lv_color_t border_col) {
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, bg, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_border_width(o, border, 0);
    lv_obj_set_style_border_color(o, border_col, 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static lv_obj_t* make_label(lv_obj_t* parent, const lv_font_t* font, lv_color_t col, const char* txt) {
    lv_obj_t* l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, col, 0);
    lv_label_set_text(l, txt);
    return l;
}

// Label centred on x, top at y, at most w wide (longer text ends in "...")
static lv_obj_t* make_centered_label(lv_obj_t* parent, const lv_font_t* font, lv_color_t col,
                                     int cx, int y, int w, const char* txt) {
    lv_obj_t* l = make_label(parent, font, col, txt);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_width(l, w);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(l, cx - w / 2, y);
    return l;
}

static void show_if(lv_obj_t* obj, bool visible) {
    if (visible) lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
}

static lv_obj_t* make_warning(lv_obj_t* parent, int right, int y) {
    lv_obj_t* box = make_box(parent, right - 28, y, 24, 23, COL_FRAME_BG, 5, 0, COL_FRAME);
    lv_obj_center(make_label(box, LV_FONT_DEFAULT, COL_STALE_WARN, LV_SYMBOL_WARNING));
    show_if(box, false);
    return box;
}

static lv_obj_t* make_banner(lv_obj_t* parent, int y) {
    lv_obj_t* box = make_box(parent, 70, y, 340, 20, lv_color_hex(0x332509), 4, 0, COL_FRAME);
    lv_obj_center(make_label(box, &inter_16, COL_STALE_WARN, ""));
    show_if(box, false);
    return box;
}

static void update_banner(lv_obj_t* box, const char*& previous, const char* text) {
    if (text == previous) return;
    if (text) lv_label_set_text_static(lv_obj_get_child(box, 0), text);
    show_if(box, text != nullptr);
    previous = text;
}

static lv_obj_t* make_dashed_line(lv_obj_t* parent, lv_point_t* pts) {
    lv_obj_t* l = lv_line_create(parent);
    lv_line_set_points(l, pts, 2);
    lv_obj_set_style_line_color(l, lv_color_white(), 0);
    lv_obj_set_style_line_width(l, 2, 0);
    lv_obj_set_style_line_dash_width(l, 6, 0);
    lv_obj_set_style_line_dash_gap(l, 5, 0);
    lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

static void set_text(lv_obj_t* l, char* last, size_t n, const char* txt) {
    if (!l || strncmp(last, txt, n) == 0) return;
    strncpy(last, txt, n - 1);
    last[n - 1] = '\0';
    lv_label_set_text(l, txt);
}

// ─── Tank settings for a slot ───────────────────────────────────────────────
// Columns are grouped water, fuel, waste, each with its own bar colour.
static TankColor tank_group(uint8_t type) {
    switch (type) {
        case TANK_FUEL: case TANK_GASOLINE: case TANK_OIL: return TANK_COLOR_FUEL;
        case TANK_GRAY: case TANK_BLACK:                  return TANK_COLOR_WASTE;
        default:                                        return TANK_COLOR_WATER; // water, live well
    }
}

static TankColor slot_group(ScreenConfig* cfg, int slot) {
    uint8_t type = TANK_WATER;
    tank_parse_path(tank_slot_path(cfg, slot), &type, NULL);
    return tank_group(type);
}

typedef struct {
    bool warn_high;      // waste: warn when filling up; supply: warn when running low
    float warn_pct;
    float alarm_pct;     // full or empty
    TankColor group;
    float capacity_m3;   // NAN = unknown
    TankReading r;
    bool stale;
} SlotView;

static SlotView read_slot(int n, int slot) {
    ScreenConfig* cfg = &screen_configs[n];
    SlotView v;
    memset(&v, 0, sizeof(v));
    const char* path = tank_slot_path(cfg, slot);
    tank_data_get(path, &v.r);
    uint8_t type = TANK_WATER;
    tank_parse_path(path, &type, NULL);
    v.group = tank_group(type);
    uint8_t dir = *tank_slot_warn_dir(cfg, slot);
    v.warn_high = dir == TANK_WARN_HIGH || (dir != TANK_WARN_LOW && tank_type_warns_high(type));
    float w = tank_slot_warn_pct(cfg, slot);
    // Defaults: waste 65% warning / 85% full, fuel and water 40% warning / 20% empty
    const float def_warn  = v.warn_high ? 65.0f : 40.0f;
    const float def_alarm = v.warn_high ? 85.0f : 20.0f;
    v.warn_pct = (w >= 1.0f && w <= 99.0f) ? w : def_warn;
    int a = tank_alarm_get(n, slot);
    v.alarm_pct = (a >= 1 && a <= 99) ? (float)a : def_alarm;
    v.capacity_m3 = v.r.capacity_m3;
    float man_l = tank_slot_capacity_l(cfg, slot);
    if (isnan(v.capacity_m3) && man_l > 0 && man_l < 1e6f) v.capacity_m3 = man_l / 1000.0f;
    v.stale = isnan(v.r.level) || v.r.age_ms > TANK_STALE_MS;
    return v;
}

// Compared with the whole percent on screen, so the colour always matches the number
static int8_t slot_state(const SlotView& v) {
    if (v.stale) return ST_STALE;
    float p = lroundf(constrain(v.r.level, 0.0f, 1.0f) * 100.0f);
    if (v.warn_high) {
        if (p >= v.alarm_pct) return ST_ALARM;
        return p >= v.warn_pct ? ST_WARN : ST_OK;
    }
    if (p <= v.alarm_pct) return ST_ALARM;
    return p <= v.warn_pct ? ST_WARN : ST_OK;
}

static lv_color_t state_color(const TankPalette& palette, int8_t st, TankColor group) {
    switch (st) {
        case ST_ALARM: return lv_color_hex(palette.rgb[TANK_COLOR_ALARM]);
        case ST_WARN:  return lv_color_hex(palette.rgb[TANK_COLOR_WARN]);
        case ST_OK:    return lv_color_hex(palette.rgb[group]);
        default:       return COL_STALE;
    }
}

static const lv_img_dsc_t* tank_icon(uint8_t type) {
    switch (type) {
        case TANK_FUEL: case TANK_GASOLINE: return &tank_icon_fuel;
        case TANK_OIL:                      return &tank_icon_oil;
        case TANK_BLACK:                    return &tank_icon_black;
        case TANK_GRAY:                     return &tank_icon_gray;
        case TANK_LIVEWELL:                 return &tank_icon_livewell;
        default:                            return &tank_icon_water;
    }
}

static const char* badge_text(int8_t st, bool warn_high) {
    if (st == ST_ALARM) return warn_high ? "FULL" : "EMPTY";
    return warn_high ? "HIGH" : "LOW";
}

static int level_y(int y, int h, float pct) {
    return y + (int)lroundf(h * (1.0f - pct / 100.0f));
}

static void pct_text(const SlotView& v, char* out, size_t n) {
    if (isnan(v.r.level)) snprintf(out, n, "--");
    else snprintf(out, n, "%d%%", (int)lroundf(constrain(v.r.level, 0.0f, 1.0f) * 100.0f));
}

// "58 L", or "58 / 80 L" when with_total
static void vol_text(const SlotView& v, bool with_total, char* out, size_t n) {
    out[0] = '\0';
    if (isnan(v.r.level) || isnan(v.capacity_m3)) return;
    String unit;
    float now = convert_unit(constrain(v.r.level, 0.0f, 1.0f) * v.capacity_m3, String("m3"), unit);
    if (with_total) {
        String u2;
        float total = convert_unit(v.capacity_m3, String("m3"), u2);
        snprintf(out, n, "%.0f / %.0f %s", now, total, unit.c_str());
    } else {
        snprintf(out, n, "%.0f %s", now, unit.c_str());
    }
}

// Fill height in px for a level (last known level when stale)
static int fill_px(const SlotView& v, int h) {
    if (isnan(v.r.level)) return 0;
    return (int)lroundf(constrain(v.r.level, 0.0f, 1.0f) * h);
}

static void place_fill(lv_obj_t* fill, int x, int y, int w, int h, int px) {
    // 4 px inside the frame; hidden when empty
    int inner_h = h - 8;
    int fh = px * inner_h / h;
    if (fh <= 0) { lv_obj_add_flag(fill, LV_OBJ_FLAG_HIDDEN); return; }
    lv_obj_clear_flag(fill, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(fill, x + 4, y + 4 + inner_h - fh);
    lv_obj_set_size(fill, w - 8, fh);
}

static void set_line_y(lv_obj_t* line, lv_point_t* pts, int x1, int x2, int y) {
    pts[0].x = x1; pts[0].y = y;
    pts[1].x = x2; pts[1].y = y;
    lv_line_set_points(line, pts, 2);
}

// ─── Touch ──────────────────────────────────────────────────────────────────
// Columns and the detail view sit above the screen's swipe overlay, so they pass
// presses and releases on to it. Touch panels bounce: one finger press can arrive
// as several short presses. Presses less than TAP_BOUNCE_MS apart are one touch,
// and a touch counts as a tap only once it has stayed released that long without
// having moved, so the view never changes under a finger that is still down.
static void tap_poll(TankScreen& s, uint32_t now) {
    if (!s.tap_pending || s.tap_down || now - s.last_release < TAP_BOUNCE_MS) return;
    s.tap_pending = false;
    if (s.tap_moved) { s.drag_end = s.last_release; return; }
    if (s.tap_role == ROLE_DETAIL) s.det_close = true;
    else s.det_open_col = s.tap_role;
}

static bool far_from_press(const TankScreen& s, const lv_point_t& p) {
    return abs(p.x - s.press_pt.x) > TAP_SLOP_PX || abs(p.y - s.press_pt.y) > TAP_SLOP_PX;
}

static void touch_cb(lv_event_t* e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING && code != LV_EVENT_RELEASED) return;
    intptr_t ud = (intptr_t)lv_event_get_user_data(e);
    int n = (int)(ud >> 8), role = (int)(ud & 0xFF);
    if (n < 0 || n >= NUM_SCREENS) return;
    TankScreen& s = t[n];
    lv_point_t p = {0, 0};
    lv_indev_t* indev = lv_indev_get_act();
    if (indev) lv_indev_get_point(indev, &p);
    uint32_t now = millis();
    const bool guarded = (int32_t)(now - s.tap_guard_until) < 0;
    if (code == LV_EVENT_PRESSED) {
        tap_poll(s, now);   // an earlier touch that has already let go
        const bool bounce = (s.tap_down || s.tap_pending) && now - s.last_release < TAP_BOUNCE_MS;
        if (bounce) {
            if (role != s.tap_role || far_from_press(s, p)) s.tap_moved = true;
        } else {
            s.press_pt = p;
            s.tap_role = role;
            // A stall in the touch reads can split one swipe into several
            // touches; the later pieces must not count as taps.
            s.tap_moved = guarded || (s.drag_end && now - s.drag_end < TAP_AFTER_DRAG_MS);
        }
        s.tap_down = true;
        s.tap_pending = false;
    } else if (code == LV_EVENT_PRESSING) {
        if (far_from_press(s, p)) s.tap_moved = true;
        return;
    } else {
        if (far_from_press(s, p)) s.tap_moved = true;
        s.last_release = now;
        s.tap_down = false;
        s.tap_pending = true;
        // A touch that bounces on after the view changed keeps the guard up
        // until it has really let go.
        if (guarded) s.tap_guard_until = now + TAP_GUARD_MS;
    }
    if (s.swipe) lv_event_send(s.swipe, code, lv_event_get_param(e));
}

static void make_touchable(lv_obj_t* obj, int n, int role) {
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_event_cb(obj, touch_cb, LV_EVENT_ALL, (void*)(intptr_t)((n << 8) | role));
}

// ─── Detail view ────────────────────────────────────────────────────────────
static void detail_close(int n) {
    TankScreen& s = t[n];
    if (s.det) {
        lv_obj_del(s.det);
        s.tap_guard_until = millis() + TAP_GUARD_MS;
    }
    s.det = s.det_fill = s.det_line = s.det_aline = s.det_cline = s.det_caline = s.det_pct = s.det_vol = s.det_chart = NULL;
    s.det_banner = s.det_warning = NULL;
    s.det_banner_text = nullptr;
    s.det_ser = NULL;
    s.det_col = -1;
}

static void detail_chart_update_current(TankScreen& s, const SlotView& v) {
    if (!s.det_chart || !s.det_ser) return;
    const lv_coord_t point = v.stale ? LV_CHART_POINT_NONE
        : (lv_coord_t)lroundf(constrain(v.r.level, 0.0f, 1.0f) * 100.0f);
    if (s.det_live_point_set && point == s.det_last_live_point) return;
    lv_chart_set_value_by_id(s.det_chart, s.det_ser, TANK_HIST_LEN, point);
    s.det_last_live_point = point;
    s.det_live_point_set = true;
}

static void detail_chart_refresh(int n, const SlotView& v) {
    TankScreen& s = t[n];
    if (!s.det_chart || !s.det_ser) return;
    static uint8_t hist[TANK_HIST_LEN];
    const TankCol& c = s.col[s.det_col];
    int got = tank_data_history(tank_slot_path(&screen_configs[n], c.slot), hist, TANK_HIST_LEN);
    // Oldest on the left; samples not taken yet stay empty, "now" is the last point
    for (int i = 0; i < TANK_HIST_LEN; i++) {
        int h = i - (TANK_HIST_LEN - got);
        lv_coord_t y = (h >= 0 && hist[h] != TANK_HIST_NONE) ? hist[h] : LV_CHART_POINT_NONE;
        lv_chart_set_value_by_id(s.det_chart, s.det_ser, i, y);
    }
    detail_chart_update_current(s, v);
    lv_chart_refresh(s.det_chart);
    s.det_chart_ms = millis();
}

static void detail_update(int n) {
    TankScreen& s = t[n];
    if (!s.det || s.det_col < 0) return;
    SlotView v = read_slot(n, s.col[s.det_col].slot);
    int8_t st = slot_state(v);
    lv_color_t col = state_color(s.palette, st, v.group);
    int px = fill_px(v, DET_TANK_H);
    if (px != s.det_last_fill_px || st != s.det_last_state) {
        place_fill(s.det_fill, DET_TANK_X, DET_TANK_Y, DET_TANK_W, DET_TANK_H, px);
        lv_obj_set_style_bg_color(s.det_fill, col, 0);
        lv_chart_set_series_color(s.det_chart, s.det_ser, v.stale ? COL_TEXT_DIM : col);
        show_if(s.det_warning, v.stale);
        s.det_last_fill_px = px;
        s.det_last_state = st;
    }
    update_banner(s.det_banner, s.det_banner_text, !v.stale ? nullptr :
                  isnan(v.r.level) ? "Tank data unavailable" : "Tank data stale");
    char b[24];
    pct_text(v, b, sizeof(b));
    set_text(s.det_pct, s.det_last_pct, sizeof(s.det_last_pct), b);
    vol_text(v, true, b, sizeof(b));
    set_text(s.det_vol, s.det_last_vol, sizeof(s.det_last_vol), b);
    if (s.det_reset_id != v.r.reset_id || millis() - s.det_chart_ms >= DETAIL_CHART_MS) {
        s.det_reset_id = v.r.reset_id;
        detail_chart_refresh(n, v);
    } else {
        detail_chart_update_current(s, v);
    }
}

static void detail_open(int n, int ci) {
    TankScreen& s = t[n];
    if (ci < 0 || ci >= s.ncol) return;
    detail_close(n);
    const int slot = s.col[ci].slot;
    const char* path = tank_slot_path(&screen_configs[n], slot);
    SlotView v = read_slot(n, slot);

    s.det = make_box(s.bg, 0, 0, 480, 480,
                     parse_color(screen_configs[n].number_bg_color, lv_color_black()), 0, 0, COL_FRAME);
    make_touchable(s.det, n, ROLE_DETAIL);
    s.det_col = ci;

    lv_obj_t* back = make_label(s.det, &inter_24, COL_TEXT_DIM, "< Tanks");
    lv_obj_set_pos(back, 16, 14);
    lv_obj_t* name = make_label(s.det, &inter_24, lv_color_white(), tank_display_name(n, slot, path).c_str());
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    lv_obj_set_width(name, 280);
    lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(name, 480 - 16 - 280, 14);
    s.det_banner = make_banner(s.det, 51);

    make_box(s.det, DET_TANK_X, DET_TANK_Y, DET_TANK_W, DET_TANK_H, COL_FRAME_BG, 16, 3, lv_color_hex(0x555555));
    s.det_fill = make_box(s.det, DET_TANK_X, DET_TANK_Y, DET_TANK_W, 1, COL_STALE, 12, 0, COL_FRAME);
    s.det_pct = make_centered_label(s.det, &inter_48, lv_color_white(),
                                    DET_TANK_X + DET_TANK_W / 2, DET_TANK_Y + DET_TANK_H + 6, 150, "--");
    s.det_vol = make_centered_label(s.det, &inter_16, COL_TEXT_DIM,
                                    DET_TANK_X + DET_TANK_W / 2, DET_TANK_Y + DET_TANK_H + 64, 150, "");

    // Last 24 h, 0-100 %, grid every 25 %
    s.det_chart = lv_chart_create(s.det);
    lv_obj_set_pos(s.det_chart, DET_CHART_X, DET_TANK_Y);
    lv_obj_set_size(s.det_chart, DET_CHART_W, DET_TANK_H);
    lv_obj_set_style_bg_color(s.det_chart, lv_color_hex(0x0B0B0B), 0);
    lv_obj_set_style_bg_opa(s.det_chart, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s.det_chart, 0, 0);
    lv_obj_set_style_radius(s.det_chart, 0, 0);
    lv_obj_set_style_pad_all(s.det_chart, 0, 0);
    lv_obj_set_style_line_color(s.det_chart, lv_color_hex(0x262626), LV_PART_MAIN);
    lv_obj_set_style_line_width(s.det_chart, 3, LV_PART_ITEMS);
    lv_obj_set_style_size(s.det_chart, 0, LV_PART_INDICATOR);   // no point markers
    lv_obj_clear_flag(s.det_chart, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_chart_set_type(s.det_chart, LV_CHART_TYPE_LINE);
    lv_chart_set_div_line_count(s.det_chart, 5, 0);
    lv_chart_set_range(s.det_chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
    lv_chart_set_point_count(s.det_chart, TANK_HIST_LEN + 1);
    lv_chart_set_update_mode(s.det_chart, LV_CHART_UPDATE_MODE_SHIFT);
    s.det_ser = lv_chart_add_series(s.det_chart, COL_TEXT_DIM, LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_set_all_value(s.det_chart, s.det_ser, LV_CHART_POINT_NONE);

    // Level lines inside the tank, and the same levels across the chart
    const int wy = level_y(DET_TANK_Y, DET_TANK_H, v.warn_pct);
    const int ay = level_y(DET_TANK_Y, DET_TANK_H, v.alarm_pct);
    s.det_line = make_dashed_line(s.det, s.det_line_pts);
    set_line_y(s.det_line, s.det_line_pts, DET_TANK_X + 4, DET_TANK_X + DET_TANK_W - 4, wy);
    const lv_color_t warn_color = lv_color_hex(s.palette.rgb[TANK_COLOR_WARN]);
    const lv_color_t alarm_color = lv_color_hex(s.palette.rgb[TANK_COLOR_ALARM]);
    lv_obj_set_style_line_color(s.det_line, warn_color, 0);
    s.det_aline = make_dashed_line(s.det, s.det_aline_pts);
    set_line_y(s.det_aline, s.det_aline_pts, DET_TANK_X + 4, DET_TANK_X + DET_TANK_W - 4, ay);
    lv_obj_set_style_line_color(s.det_aline, alarm_color, 0);
    s.det_cline = make_dashed_line(s.det, s.det_cline_pts);
    set_line_y(s.det_cline, s.det_cline_pts, DET_CHART_X, DET_CHART_X + DET_CHART_W, wy);
    lv_obj_set_style_line_color(s.det_cline, warn_color, 0);
    s.det_caline = make_dashed_line(s.det, s.det_caline_pts);
    set_line_y(s.det_caline, s.det_caline_pts, DET_CHART_X, DET_CHART_X + DET_CHART_W, ay);
    lv_obj_set_style_line_color(s.det_caline, alarm_color, 0);
    s.det_warning = make_warning(s.det, DET_TANK_X + DET_TANK_W, DET_TANK_Y + 4);

    lv_obj_t* l = make_label(s.det, &inter_16, COL_TEXT_DIM, "-24 h");
    lv_obj_set_pos(l, DET_CHART_X, DET_TANK_Y + DET_TANK_H + 8);
    l = make_label(s.det, &inter_16, COL_TEXT_DIM, "now");
    lv_obj_update_layout(l);
    lv_obj_set_pos(l, DET_CHART_X + DET_CHART_W - lv_obj_get_width(l), DET_TANK_Y + DET_TANK_H + 8);
    l = make_label(s.det, &inter_16, COL_TEXT_DIM, "last 24 hours");
    lv_obj_update_layout(l);
    lv_obj_set_pos(l, DET_CHART_X + (DET_CHART_W - lv_obj_get_width(l)) / 2, DET_TANK_Y + DET_TANK_H + 8);

    s.det_last_fill_px = -1;
    s.det_last_state = ST_NONE;
    s.det_live_point_set = false;
    s.det_reset_id = v.r.reset_id;
    s.det_chart_ms = millis();
    s.det_last_pct[0] = s.det_last_vol[0] = '\x01';   // force the first text update
    s.det_opened = millis();
    detail_update(n);
    detail_chart_refresh(n, v);
    s.tap_guard_until = millis() + TAP_GUARD_MS;
}

// ─── Main view ──────────────────────────────────────────────────────────────
void tank_display_create(int n) {
    if (n < 0 || n >= NUM_SCREENS || !t) return;
    tank_display_destroy(n);
    lv_obj_t* scr = screen_obj(n);
    if (!scr) return;
    TankScreen& s = t[n];
    ScreenConfig* cfg = &screen_configs[n];
    s.det_col = -1;
    s.det_open_col = -1;

    s.palette = tank_palette_get(n);
    s.bg = make_box(scr, 0, 0, 480, 480, parse_color(cfg->number_bg_color, lv_color_black()), 0, 0, COL_FRAME);

    int slots[TANK_SLOTS];
    s.ncol = 0;
    for (int g = TANK_COLOR_WATER; g <= TANK_COLOR_WASTE; g++)
        for (int i = 0; i < TANK_SLOTS; i++)
            if (tank_parse_path(tank_slot_path(cfg, i), NULL, NULL) && slot_group(cfg, i) == g)
                slots[s.ncol++] = i;

    if (s.ncol == 0) {
        lv_obj_t* l = make_label(s.bg, &inter_24, COL_TEXT_DIM, "No tanks set up.\nChoose them in the\nweb settings.");
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(l);
    }

    const int nc = s.ncol;
    const int gap = nc > 4 ? 12 : 20;
    const int w = nc ? min(160, (440 - gap * (nc - 1)) / nc) : 0;
    const int x0 = (480 - (nc * w + gap * (nc - 1))) / 2;
    const lv_font_t* pct_font  = nc <= 3 ? &inter_48 : &inter_24;
    const lv_font_t* name_font = nc <= 2 ? &inter_24 : &inter_16;
    const int pct_y = nc <= 3 ? COL_Y - 59 : COL_Y - 36;
    for (int i = 0; i < nc; i++) {
        TankCol& c = s.col[i];
        c.slot = slots[i];
        c.x = x0 + i * (w + gap);
        c.w = w;
        const char* path = tank_slot_path(cfg, c.slot);
        c.frame = make_box(s.bg, c.x, COL_Y, w, COL_H, COL_FRAME_BG, 12, 2, COL_FRAME);
        c.fill  = make_box(s.bg, c.x, COL_Y, w, 1, COL_STALE, 9, 0, COL_FRAME);
        c.line  = make_dashed_line(s.bg, c.line_pts);
        c.aline = make_dashed_line(s.bg, c.aline_pts);
        lv_obj_set_style_line_color(c.aline, lv_color_hex(s.palette.rgb[TANK_COLOR_ALARM]), 0);
        c.pct   = make_centered_label(s.bg, pct_font, lv_color_white(), c.x + w / 2, pct_y, w + gap, "--");
        uint8_t type = TANK_WATER;
        tank_parse_path(path, &type, NULL);
        const int icon_y = COL_Y + COL_H + 6;
        c.icon = lv_img_create(s.bg);
        lv_img_set_src(c.icon, tank_icon(type));
        lv_obj_set_pos(c.icon, c.x + (w - ICON_SIZE) / 2, icon_y);
        lv_obj_set_style_img_recolor_opa(c.icon, LV_OPA_COVER, 0);
        const int name_y = icon_y + ICON_SIZE + 4;
        c.name  = make_centered_label(s.bg, name_font, lv_color_hex(0xCCCCCC), c.x + w / 2,
                                      name_y, w + gap - 4, tank_display_name(n, c.slot, path).c_str());
        lv_obj_set_height(c.name, name_font->line_height);
        c.vol   = nc <= 4 ? make_centered_label(s.bg, &inter_16, COL_TEXT_DIM, c.x + w / 2,
                                                name_y + (nc <= 2 ? 30 : 22), w + gap - 4, "") : NULL;
        // HIGH / FULL or LOW / EMPTY badge across the middle of the column
        const int bi = nc > 4 ? 1 : 6;   // "EMPTY" only just fits a narrow column
        c.badge = make_box(s.bg, c.x + bi, COL_Y + COL_H / 2 - 18, w - 2 * bi, 32, lv_color_black(), 6, 0, COL_FRAME);
        lv_obj_set_style_bg_opa(c.badge, LV_OPA_60, 0);
        lv_obj_t* bl = make_label(c.badge, nc > 4 ? &inter_16 : &inter_24, lv_color_white(), "FULL");
        lv_obj_center(bl);
        lv_obj_add_flag(c.badge, LV_OBJ_FLAG_HIDDEN);
        c.warning = make_warning(s.bg, c.x + w, COL_Y + 4);
        // Tap target: the whole column strip
        c.hit = lv_obj_create(s.bg);
        lv_obj_remove_style_all(c.hit);
        lv_obj_set_pos(c.hit, c.x - gap / 2, 0);
        lv_obj_set_size(c.hit, w + gap, 480);
        make_touchable(c.hit, n, i);
        c.last_fill_px = -1;
        c.last_state = ST_NONE;
        c.last_pct[0] = c.last_vol[0] = '\x01';
    }
    s.banner = make_banner(s.bg, 1);

    // The screen's swipe overlay: a full-screen clickable plain object made by
    // ui_ScreenN.c. Our touch objects forward to it so swipes still work.
    lv_obj_update_layout(scr);
    s.swipe = NULL;
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(scr); ++i) {
        lv_obj_t* ch = lv_obj_get_child(scr, i);
        if (ch != s.bg && lv_obj_check_type(ch, &lv_obj_class)
            && lv_obj_has_flag(ch, LV_OBJ_FLAG_CLICKABLE)
            && lv_obj_get_width(ch) >= 480 && lv_obj_get_height(ch) >= 480) {
            s.swipe = ch;
            break;
        }
    }
    if (!s.swipe) Serial.println("[TANKS] swipe overlay not found");
    s.last_update = 0;
    tank_display_update(n);
}

void tank_display_destroy(int n) {
    if (n < 0 || n >= NUM_SCREENS || !t) return;
    if (t[n].bg) lv_obj_del(t[n].bg);
    memset(&t[n], 0, sizeof(t[n]));
    t[n].det_col = t[n].det_open_col = -1;
}

void tank_display_update(int n) {
    if (n < 0 || n >= NUM_SCREENS || !t || !t[n].bg) return;
    TankScreen& s = t[n];

    tap_poll(s, millis());
    // Change the view only once no touch is down or still settling, so a later
    // press can't be applied to the view it didn't start on.
    if (!s.tap_down && !s.tap_pending) {
        if (s.det_close) { s.det_close = false; detail_close(n); }
        if (s.det_open_col >= 0) { int c = s.det_open_col; s.det_open_col = -1; detail_open(n, c); }
    }
    if (s.det && millis() - s.det_opened > DETAIL_TIMEOUT_MS) detail_close(n);

    uint32_t now = millis();
    if (s.last_update && now - s.last_update < UPDATE_MS) return;
    s.last_update = now;

    if (s.det) { detail_update(n); return; }

    int affected = 0, unavailable = 0;
    for (int i = 0; i < s.ncol; i++) {
        TankCol& c = s.col[i];
        SlotView v = read_slot(n, c.slot);
        if (v.stale) {
            ++affected;
            if (isnan(v.r.level)) ++unavailable;
        }
        int8_t st = slot_state(v);
        int px = fill_px(v, COL_H);
        if (px != c.last_fill_px || st != c.last_state) {
            place_fill(c.fill, c.x, COL_Y, c.w, COL_H, px);
            const lv_color_t col = state_color(s.palette, st, v.group);
            lv_obj_set_style_bg_color(c.fill, col, 0);
            set_line_y(c.line, c.line_pts, c.x + 4, c.x + c.w - 4, level_y(COL_Y, COL_H, v.warn_pct));
            set_line_y(c.aline, c.aline_pts, c.x + 4, c.x + c.w - 4, level_y(COL_Y, COL_H, v.alarm_pct));
            const lv_color_t icon_color = isnan(v.r.level) ? state_color(s.palette, ST_OK, v.group) : col;
            lv_obj_set_style_img_recolor(c.icon, icon_color, 0);
            show_if(c.warning, v.stale);
            bool badge = st == ST_WARN || st == ST_ALARM;
            if (badge) {
                lv_label_set_text(lv_obj_get_child(c.badge, 0), badge_text(st, v.warn_high));
                lv_obj_clear_flag(c.badge, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(c.badge, LV_OBJ_FLAG_HIDDEN);
            }
            c.last_fill_px = px;
            c.last_state = st;
        }
        char b[24];
        pct_text(v, b, sizeof(b));
        set_text(c.pct, c.last_pct, sizeof(c.last_pct), b);
        if (c.vol) {
            vol_text(v, s.ncol <= 2, b, sizeof(b));
            set_text(c.vol, c.last_vol, sizeof(c.last_vol), b);
        }
    }
    const char* text = nullptr;
    if (affected) {
        const bool all = affected == s.ncol;
        if (!unavailable) text = all ? "All tank data stale" : "Some tank data stale";
        else if (unavailable == affected) text = all ? "All tank data unavailable" : "Some tank data unavailable";
        else text = all ? "All tank data stale or unavailable" : "Some tank data stale or unavailable";
    }
    update_banner(s.banner, s.banner_text, text);
}
