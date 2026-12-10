#include "psram_alloc.h"
#include "ais_display.h"
#include "ais_targets.h"
#include "ais_select.h"
#include "ais_vector.h"
#include "display_refresh.h"
#include "canvas_render.h"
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
#define SELECT_ARM         6   // length of each bracket arm
#define KN_PER_MS     1.94384f
#define AIS_MAX_NAMES     10   // names shown on at most this many targets (nearest)

// ─── AIS target data ─────────────────────────────────────────────────────────
// Up to AIS_MAX_TARGETS vessels are tracked (ais_targets.h: motion
// confirmation, lost after 6 min, removed after 10 min). The nearest
// AIS_MAX_DRAWN of those inside the range are drawn.
static ais::TargetStore g_ais_store(psram_array<ais::Target>(AIS_MAX_TARGETS), AIS_MAX_TARGETS);  // PSRAM, see psram_alloc.h
static SemaphoreHandle_t g_ais_mutex = NULL;

// Snapshot taken under the mutex so the plot can be updated without holding it.
typedef struct {
    uint32_t mmsi;
    float lat, lon, cog, sog;
    float dist_m;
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
// The plot is built from LVGL objects, not a canvas, so a change only redraws
// the small area around what moved. Repainting a whole 480x480 canvas about
// once a second made the picture slip sideways now and then: the canvas and
// the frame buffer are both in PSRAM, and the panel's DMA ran short.
#define AIS_MAX_RINGS 5
static lv_obj_t*   a_bg[NUM_SCREENS]        = {};
static lv_obj_t*   a_touch[NUM_SCREENS]     = {};   // transparent layer: taps on vessels
static lv_obj_t*   a_range_lbl[NUM_SCREENS] = {};
static lv_obj_t*   a_vect_lbl[NUM_SCREENS]  = {};
static lv_obj_t*   a_sog_lbl[NUM_SCREENS]   = {};
static lv_obj_t*   a_cog_lbl[NUM_SCREENS]   = {};
static lv_obj_t*   a_tgt_lbl[NUM_SCREENS]   = {};
static lv_obj_t*   a_north[NUM_SCREENS]     = {};
static lv_obj_t*   a_ring[NUM_SCREENS][AIS_MAX_RINGS] = {};
static int         a_ring_range[NUM_SCREENS] = {-1,-1,-1,-1,-1};
static lv_obj_t*   a_zoom_btn[NUM_SCREENS][2] = {};   // [0] = -, [1] = +
static lv_obj_t*   a_bracket[NUM_SCREENS][4] = {};    // selection corners
// Range changed on the display: saved when the AIS screen is left (saving to
// internal flash briefly glitches the picture, so not while it's being watched),
// or this long after the last press if the screen is never left
#define AIS_RANGE_SAVE_LATEST_MS 300000UL
static int           g_range_save_screen = -1;
static unsigned long g_range_save_at = 0;
static unsigned long g_range_retry_at = 0;   // after a save that has to be retried
static lv_obj_t*  (*a_tgt_line)[AIS_MAX_DRAWN] = psram_array<lv_obj_t*[AIS_MAX_DRAWN]>(NUM_SCREENS);
static lv_obj_t*  (*a_tgt_name)[AIS_MAX_DRAWN] = psram_array<lv_obj_t*[AIS_MAX_DRAWN]>(NUM_SCREENS);
static uint16_t   (*a_tgt_col)[AIS_MAX_DRAWN]  = psram_array<uint16_t[AIS_MAX_DRAWN]>(NUM_SCREENS);
// Triangle points for each target's line object (LVGL keeps the pointer)
static lv_point_t (*a_tgt_pts)[AIS_MAX_DRAWN][4] = psram_array<lv_point_t[AIS_MAX_DRAWN][4]>(NUM_SCREENS);
// Movement vectors (ais_vector.h): a line from the bow and its end marker, a
// tick or a chevron. Created before the symbols so they stay behind them.
static lv_obj_t*  (*a_vec_line)[AIS_MAX_DRAWN] = psram_array<lv_obj_t*[AIS_MAX_DRAWN]>(NUM_SCREENS);
static lv_obj_t*  (*a_vec_mark)[AIS_MAX_DRAWN] = psram_array<lv_obj_t*[AIS_MAX_DRAWN]>(NUM_SCREENS);
static ais_vector::Vector (*a_vec)[AIS_MAX_DRAWN] = psram_array<ais_vector::Vector[AIS_MAX_DRAWN]>(NUM_SCREENS);
static lv_point_t (*a_vec_pts)[AIS_MAX_DRAWN][2]  = psram_array<lv_point_t[AIS_MAX_DRAWN][2]>(NUM_SCREENS);
static lv_point_t (*a_mark_pts)[AIS_MAX_DRAWN][3] = psram_array<lv_point_t[AIS_MAX_DRAWN][3]>(NUM_SCREENS);

// ─── Redraw state (module scope so create() can force a redraw) ──────────────
static unsigned long a_last_redraw[NUM_SCREENS] = {};
static display_refresh::Gate a_visual_gate[NUM_SCREENS];
static display_refresh::OwnVelocity a_card_vel[NUM_SCREENS] = {};  // last shown in the card
static uint32_t      a_prev_revision[NUM_SCREENS]  = {};
static int           a_prev_lost_count[NUM_SCREENS] = {};
static float         a_prev_cog[NUM_SCREENS]    = {NAN,NAN,NAN,NAN,NAN};
static float         a_prev_sog[NUM_SCREENS]    = {NAN,NAN,NAN,NAN,NAN};
static float         a_prev_hdg[NUM_SCREENS]    = {NAN,NAN,NAN,NAN,NAN};
static float         a_prev_lat[NUM_SCREENS]    = {NAN,NAN,NAN,NAN,NAN};
static float         a_prev_lon[NUM_SCREENS]    = {NAN,NAN,NAN,NAN,NAN};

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
static lv_point_t a_press_pt[NUM_SCREENS] = {};
static lv_obj_t* a_swipe[NUM_SCREENS]    = {};  // the screen's swipe overlay
static lv_obj_t* a_info_btn[NUM_SCREENS] = {};
static lv_obj_t* a_card[NUM_SCREENS]     = {};
static lv_obj_t* a_prev_btn[NUM_SCREENS] = {};
static lv_obj_t* a_next_btn[NUM_SCREENS] = {};
static lv_obj_t* a_card_title[NUM_SCREENS]  = {};
static lv_obj_t* a_card_val[NUM_SCREENS][6] = {};
static lv_obj_t* a_card_status[NUM_SCREENS] = {};
static lv_obj_t* a_card_count[NUM_SCREENS]  = {};

enum AisTouch { TOUCH_NONE, TOUCH_RADAR, TOUCH_INFO, TOUCH_CLOSE, TOUCH_PREV, TOUCH_NEXT };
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

// Static shapes (LVGL keeps pointers to these; same for every screen)
static lv_point_t xhair_v_pts[2] = {{0, 0}, {0, 2 * PLOT_RADIUS}};
static lv_point_t xhair_h_pts[2] = {{0, 0}, {2 * PLOT_RADIUS, 0}};
// Own ship: a diamond 16 wide and 2*OWN_SHIP_SIZE tall, pointing up
static lv_point_t own_pts[5] = {{8, 0}, {16, OWN_SHIP_SIZE}, {8, 2 * OWN_SHIP_SIZE}, {0, OWN_SHIP_SIZE}, {8, 0}};
// Selection corners: top-left, top-right, bottom-left, bottom-right
static const int8_t bracket_sx[4] = {-1, 1, -1, 1};
static const int8_t bracket_sy[4] = {-1, -1, 1, 1};
static lv_point_t bracket_pts[4][3] = {
    {{0, SELECT_ARM}, {0, 0}, {SELECT_ARM, 0}},
    {{0, 0}, {SELECT_ARM, 0}, {SELECT_ARM, SELECT_ARM}},
    {{0, 0}, {0, SELECT_ARM}, {SELECT_ARM, SELECT_ARM}},
    {{0, SELECT_ARM}, {SELECT_ARM, SELECT_ARM}, {SELECT_ARM, 0}},
};

static lv_obj_t* make_line(lv_obj_t* parent, lv_color_t col, int width) {
    lv_obj_t* l = lv_line_create(parent);
    lv_obj_set_style_line_color(l, col, 0);
    lv_obj_set_style_line_width(l, width, 0);
    lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return l;
}

// Show/hide without invalidating when nothing changes
static void set_shown(lv_obj_t* o, bool shown) {
    if (!o) return;
    bool hidden = lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN);
    if (hidden != shown) return;
    if (shown) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
    else       lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

// Range rings (rebuilt only when the range changes)
static void build_rings(int n, uint8_t range_id) {
    for (int r = 0; r < AIS_MAX_RINGS; r++) {
        if (a_ring[n][r]) { lv_obj_del(a_ring[n][r]); a_ring[n][r] = NULL; }
    }
    int n_rings = ais_range_preset(range_id)->ring_count;
    if (n_rings > AIS_MAX_RINGS) n_rings = AIS_MAX_RINGS;
    lv_color_t ring_col = lv_color_make(40, 80, 40);
    for (int r = 1; r <= n_rings; r++) {
        int ring_r = (PLOT_RADIUS * r) / n_rings;
        lv_obj_t* c = lv_obj_create(a_bg[n]);
        lv_obj_remove_style_all(c);
        lv_obj_set_size(c, ring_r * 2 + 1, ring_r * 2 + 1);
        lv_obj_align(c, LV_ALIGN_CENTER, 0, 0);
        lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_color(c, ring_col, 0);
        lv_obj_set_style_border_width(c, 1, 0);
        lv_obj_set_style_border_opa(c, LV_OPA_COVER, 0);
        lv_obj_clear_flag(c, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_move_background(c);   // under the targets
        a_ring[n][r - 1] = c;
    }
    a_ring_range[n] = range_id;
}

// Show a target's movement vector, moving its line objects only when it changed
static void set_vector(int n, int t, const ais_vector::Vector& v) {
    lv_obj_t* ln = a_vec_line[n][t];
    lv_obj_t* mk = a_vec_mark[n][t];
    if (v == a_vec[n][t]) return;
    a_vec[n][t] = v;
    lv_obj_invalidate(ln);   // clear the old line and marker
    lv_obj_invalidate(mk);
    set_shown(ln, v.shown);
    int marks = v.end == ais_vector::End::Tick ? 2 : v.end == ais_vector::End::Chevron ? 3 : 0;
    set_shown(mk, v.shown && marks > 0);
    if (!v.shown) return;
    int mx = std::min(v.x1, v.x2), my = std::min(v.y1, v.y2);
    a_vec_pts[n][t][0] = {(lv_coord_t)(v.x1 - mx), (lv_coord_t)(v.y1 - my)};
    a_vec_pts[n][t][1] = {(lv_coord_t)(v.x2 - mx), (lv_coord_t)(v.y2 - my)};
    lv_line_set_points(ln, a_vec_pts[n][t], 2);
    lv_obj_set_pos(ln, mx, my);
    if (!marks) return;
    mx = v.mx[0]; my = v.my[0];
    for (int i = 1; i < marks; ++i) { mx = std::min<int>(mx, v.mx[i]); my = std::min<int>(my, v.my[i]); }
    for (int i = 0; i < marks; ++i)
        a_mark_pts[n][t][i] = {(lv_coord_t)(v.mx[i] - mx), (lv_coord_t)(v.my[i] - my)};
    lv_line_set_points(mk, a_mark_pts[n][t], marks);
    lv_obj_set_pos(mk, mx, my);
}

// ─── Range buttons ───────────────────────────────────────────────────────────
extern bool save_screen_config_now(int s);
extern void tap_reset_ignore_press();

// Dim a button at the end of the range list
static void ais_zoom_update(int n) {
    uint8_t range = screen_configs[n].graph_time_range;
    for (int plus = 0; plus < 2; ++plus) {
        lv_obj_t* b = a_zoom_btn[n][plus];
        if (!b) continue;
        if (ais_range_step(range, plus) != range) lv_obj_clear_state(b, LV_STATE_DISABLED);
        else lv_obj_add_state(b, LV_STATE_DISABLED);
    }
}

// + zooms in (smaller range), - zooms out (bigger range)
static void zoom_btn_cb(lv_event_t* e) {
    lv_event_code_t code = lv_event_get_code(e);
    int v = (int)(intptr_t)lv_event_get_user_data(e);
    int n = v / 2, plus = v % 2;
    if (n < 0 || n >= NUM_SCREENS) return;
    // A press right after this button's last release is contact bounce, not
    // another step (same rule as the radar and info box touches).
    static uint32_t last_release_ms[NUM_SCREENS][2] = {};
    static bool press_ok[NUM_SCREENS][2] = {};
    uint32_t now = millis();
    if (code == LV_EVENT_PRESSED) {
        tap_reset_ignore_press();   // not a brightness tap
        press_ok[n][plus] = (now - last_release_ms[n][plus]) >= TAP_BOUNCE_MS;
        return;
    }
    if (code == LV_EVENT_RELEASED) { last_release_ms[n][plus] = now; return; }
    if (code != LV_EVENT_CLICKED || !press_ok[n][plus]) return;
    uint8_t idx = screen_configs[n].graph_time_range;
    uint8_t nidx = ais_range_step(idx, plus);
    if (nidx == idx) return;
    screen_configs[n].graph_time_range = nidx;
    ais_zoom_update(n);
    a_last_redraw[n] = 0;   // update the plot on the next pass
    g_range_save_screen = n;
    g_range_save_at = millis() + AIS_RANGE_SAVE_LATEST_MS;
    g_range_retry_at = 0;
    Serial.printf("[AIS] range -> %s (screen %d)\n", ais_range_preset(nidx)->label, n + 1);
}

static lv_obj_t* make_zoom_btn(int n, int plus) {
    lv_obj_t* b = lv_btn_create(a_bg[n]);
    lv_obj_set_size(b, 56, 56);
    // Top right: the bottom right corner has the vessel info box
    lv_obj_align(b, LV_ALIGN_TOP_RIGHT, -8, plus ? 8 : 72);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_bg_color(b, lv_color_make(0, 40, 20), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_70, 0);
    lv_obj_set_style_bg_color(b, lv_color_make(40, 100, 40), LV_STATE_PRESSED);
    lv_obj_set_style_border_color(b, lv_color_make(100, 200, 100), 0);
    lv_obj_set_style_border_width(b, 2, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_opa(b, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* l = lv_label_create(b);
    lv_label_set_text(l, plus ? "+" : "-");
    lv_obj_set_style_text_font(l, &inter_24, 0);
    lv_obj_set_style_text_color(l, lv_color_make(100, 200, 100), 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, zoom_btn_cb, LV_EVENT_ALL, (void*)(intptr_t)(n * 2 + plus));
    return b;
}

// Called from loop(): saves a range changed on the display once its screen is
// left (or after AIS_RANGE_SAVE_LATEST_MS)
void ais_display_poll() {
    if (g_range_save_screen < 0) return;
    bool left = ui_get_current_screen() != g_range_save_screen + 1;   // 1-based
    if (!left && (long)(millis() - g_range_save_at) < 0) return;
    if (g_range_retry_at && (long)(millis() - g_range_retry_at) < 0) return;
    int s = g_range_save_screen;
    if (save_screen_config_now(s)) { g_range_save_screen = -1; g_range_retry_at = 0; }
    else g_range_retry_at = millis() + 5000;   // try again shortly
}

// ─── Info box ─────────────────────────────────────────────────────────────────
static void ais_info_show(int n) {
    bool open = a_info[n].open;
    set_shown(a_info_btn[n], !open);
    set_shown(a_card[n], open);
    bool arrows = open && a_plotted_count[n] > 1;
    set_shown(a_prev_btn[n], arrows);
    set_shown(a_next_btn[n], arrows);
}

static void ais_tap(int n, int role, lv_point_t p) {
    AisInfo& s = a_info[n];
    const ais_select::Plotted* list = a_plotted[n];
    size_t count = list ? a_plotted_count[n] : 0;
    switch (role) {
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
        if (role != TOUCH_RADAR) tap_reset_ignore_press();   // a button, not a brightness tap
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
        float dist_m = t.dist_m;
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
    if (lv_obj_get_style_text_color(a_card_status[n], 0).full != status_col.full)
        lv_obj_set_style_text_color(a_card_status[n], status_col, 0);
    canvas_label_if_changed(a_card_count[n], count_txt);
}

// ─── Public: Create ──────────────────────────────────────────────────────────
void ais_display_create(int n) {
    if (n < 0 || n >= NUM_SCREENS) return;
    ais_display_destroy(n);

    if (!g_ais_mutex) g_ais_mutex = xSemaphoreCreateMutex();
    if (!g_ais_mutex || !g_ais_store.capacity() || !g_ais_draw || !a_tgt_line || !a_tgt_name
        || !a_tgt_col || !a_tgt_pts || !a_vec_line || !a_vec_mark || !a_vec || !a_vec_pts || !a_mark_pts) {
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
    lv_obj_set_style_radius(a_bg[n], 0, 0);
    lv_obj_set_style_pad_all(a_bg[n], 0, 0);
    lv_obj_clear_flag(a_bg[n], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(a_bg[n], LV_OBJ_FLAG_FLOATING);  // Ignore parent layout

    // Transparent layer for tapping a vessel to select it. Nothing on the plot
    // is clickable, so the buttons and card made later sit above it.
    a_touch[n] = lv_obj_create(a_bg[n]);
    lv_obj_remove_style_all(a_touch[n]);
    lv_obj_set_size(a_touch[n], 480, 480);
    lv_obj_set_pos(a_touch[n], 0, 0);
    ais_touchable(a_touch[n], n, TOUCH_RADAR);

    // Cross hairs through the centre
    lv_color_t xhair_col = lv_color_make(30, 60, 30);
    lv_obj_t* xv = make_line(a_bg[n], xhair_col, 1);
    lv_line_set_points(xv, xhair_v_pts, 2);
    lv_obj_set_pos(xv, DISPLAY_CX, DISPLAY_CY - PLOT_RADIUS);
    lv_obj_t* xh = make_line(a_bg[n], xhair_col, 1);
    lv_line_set_points(xh, xhair_h_pts, 2);
    lv_obj_set_pos(xh, DISPLAY_CX - PLOT_RADIUS, DISPLAY_CY);

    // Movement vectors, behind own ship and every target symbol
    for (int t = 0; t < AIS_MAX_DRAWN; t++) {
        a_vec_line[n][t] = make_line(a_bg[n], col_moving(), 1);
        a_vec_mark[n][t] = make_line(a_bg[n], col_moving(), 1);
        lv_obj_add_flag(a_vec_line[n][t], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(a_vec_mark[n][t], LV_OBJ_FLAG_HIDDEN);
        memset(&a_vec[n][t], 0, sizeof(a_vec[n][t]));
    }

    // Own ship (centre, pointing up)
    lv_obj_t* own = make_line(a_bg[n], lv_color_white(), 2);
    lv_line_set_points(own, own_pts, 5);
    lv_obj_set_pos(own, DISPLAY_CX - 8, DISPLAY_CY - OWN_SHIP_SIZE);

    // North marker (moved round the plot as the boat turns)
    a_north[n] = lv_label_create(a_bg[n]);
    lv_label_set_text(a_north[n], "N");
    lv_obj_set_style_text_font(a_north[n], &inter_16, 0);
    lv_obj_set_style_text_color(a_north[n], lv_color_make(255, 50, 50), 0);
    lv_obj_set_align(a_north[n], LV_ALIGN_CENTER);
    lv_obj_set_pos(a_north[n], 0, -(PLOT_RADIUS + 12));

    // Target triangles and names, hidden until used
    lv_color_t tgt_col  = motion_color(ais::Motion::Unconfirmed);
    lv_color_t name_col = lv_color_make(0, 150, 220);
    for (int t = 0; t < AIS_MAX_DRAWN; t++) {
        a_tgt_line[n][t] = make_line(a_bg[n], tgt_col, 2);
        a_tgt_col[n][t] = tgt_col.full;
        lv_obj_add_flag(a_tgt_line[n][t], LV_OBJ_FLAG_HIDDEN);
        memset(a_tgt_pts[n][t], 0, sizeof(a_tgt_pts[n][t]));
        lv_obj_t* nm = lv_label_create(a_bg[n]);
        lv_label_set_text(nm, "");
        lv_obj_set_style_text_font(nm, &inter_16, 0);
        lv_obj_set_style_text_color(nm, name_col, 0);
        lv_obj_set_align(nm, LV_ALIGN_TOP_MID);
        lv_obj_add_flag(nm, LV_OBJ_FLAG_HIDDEN);
        a_tgt_name[n][t] = nm;
    }

    // Yellow corner brackets round the selected vessel
    for (int c = 0; c < 4; ++c) {
        a_bracket[n][c] = make_line(a_bg[n], col_highlight(), 2);
        lv_line_set_points(a_bracket[n][c], bracket_pts[c], 3);
        lv_obj_add_flag(a_bracket[n][c], LV_OBJ_FLAG_HIDDEN);
    }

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
    make_label(a_tgt_lbl[n],   "TGT: 0", green, LV_ALIGN_TOP_RIGHT,  -72,  8);
    make_label(a_cog_lbl[n],   "COG ---", grey,  LV_ALIGN_BOTTOM_LEFT,  8, -28);
    make_label(a_sog_lbl[n],   "SOG ---", grey,  LV_ALIGN_BOTTOM_LEFT,  8,  -8);

    // Range buttons, top right
    a_zoom_btn[n][0] = make_zoom_btn(n, 0);
    a_zoom_btn[n][1] = make_zoom_btn(n, 1);
    ais_zoom_update(n);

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
    a_plotted[n] = psram_array<ais_select::Plotted>(AIS_MAX_DRAWN);
    a_plotted_count[n] = 0;
    ais_info_create(n);

    // Force a full update on the next update call (after a destroy+create,
    // e.g. when the screen's settings are saved).
    a_ring_range[n] = -1;
    a_last_redraw[n] = 0;
    a_visual_gate[n] = {};
    a_prev_cog[n] = a_prev_sog[n] = a_prev_hdg[n] = NAN;
    a_prev_lat[n] = a_prev_lon[n] = NAN;

    Serial.printf("[AIS] Display created on screen %d\n", n);
}

// ─── Public: Update ──────────────────────────────────────────────────────────
void ais_display_update(int n, float own_lat, float own_lon,
                        float own_cog, float own_sog, float own_hdg) {
    if (n < 0 || n >= NUM_SCREENS) return;
    if (!a_bg[n]) return;

    uint32_t now = millis();
    if (!a_visual_gate[n].due(now)) return;
    a_visual_gate[n].commit(now);

    // Range from config (repurpose graph_time_range field)
    uint8_t range_id = screen_configs[n].graph_time_range;
    const AisRangePreset* range = ais_range_preset(range_id);
    float range_m = range->nautical_miles * AIS_NM_TO_METRES;

    // Only update when something on the plot changed: target data, own
    // course/speed, or own position by more than about a pixel. At most once
    // a second, plus every 30 s. Taps on the display update straight away.
    bool own_moved = (isnan(own_lat) != isnan(a_prev_lat[n]))
                  || (!isnan(own_lat) && !isnan(own_lon) && !isnan(a_prev_lon[n]) &&
                      haversine_m(own_lat, own_lon, a_prev_lat[n], a_prev_lon[n]) > range_m / PLOT_RADIUS);
    bool own_changed = own_moved
                     || display_refresh::angle_changed(own_cog, a_prev_cog[n])
                     || display_refresh::angle_changed(own_hdg, a_prev_hdg[n])
                     || (isnan(own_sog) != isnan(a_prev_sog[n]))
                     || (!isnan(own_sog) && fabsf(own_sog - a_prev_sog[n]) > 0.05f);
    // CPA/TCPA depend on own COG/SOG; refresh the card when they change
    display_refresh::OwnVelocity vel = {own_cog, own_sog};
    bool card_stale = a_info[n].open && vel.differs(a_card_vel[n]);

    // Snapshot targets. If the lock is busy, keep the current plot and try
    // again on the next call.
    if (!g_ais_mutex || !xSemaphoreTake(g_ais_mutex, pdMS_TO_TICKS(20))) return;
    now = millis();
    g_ais_store.prune(now);
    int lost_count = 0;
    for (size_t t = 0; t < g_ais_store.capacity(); ++t) {
        const ais::Target& target = g_ais_store.at(t);
        if (target.has_position && g_ais_store.state(target, now) == ais::State::Lost)
            ++lost_count;
    }
    bool targets_changed = g_ais_store.revision() != a_prev_revision[n]
                        || lost_count != a_prev_lost_count[n];
    unsigned long since = now - a_last_redraw[n];
    bool force = a_last_redraw[n] == 0 || a_ui_dirty[n];
    bool due = force || since >= 30000
            || ((targets_changed || own_changed || card_stale) && since >= 1000);
    if (!due) {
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

    a_last_redraw[n] = now ? now : 1;
    a_prev_revision[n]   = revision;
    a_prev_lost_count[n] = lost_count;
    a_ui_dirty[n] = false;
    a_prev_cog[n] = own_cog;
    a_prev_sog[n] = own_sog;
    a_prev_hdg[n] = own_hdg;
    a_prev_lat[n] = own_lat;
    a_prev_lon[n] = own_lon;

    uint32_t render_start = (uint32_t)esp_timer_get_time();
    if (range_id != a_ring_range[n]) build_rings(n, range_id);

    // Head-up: rotate by heading, falling back to COG
    float ref_hdg = isnan(own_hdg) ? own_cog : own_hdg;
    float rot = isnan(ref_hdg) ? 0.0f : ref_hdg;

    // ── North marker ─────────────────────────────────────────────────────────
    {
        float na = -rot * DEG_TO_RAD;
        int nx = (int)((PLOT_RADIUS + 12) * sinf(na));
        int ny = -(int)((PLOT_RADIUS + 12) * cosf(na));
        lv_obj_set_pos(a_north[n], nx, ny);   // only redraws if it moved
    }

    // ── Targets in range, nearest first; the nearest AIS_MAX_DRAWN are drawn ─
    bool have_own = !isnan(own_lat) && !isnan(own_lon);
    int in_range = 0, visible_count = 0;
    for (int t = 0; t < draw_count && have_own; t++) {
        AisDrawTarget& tgt = g_ais_draw[t];
        float dist_m = haversine_m(own_lat, own_lon, tgt.lat, tgt.lon);
        float fraction;
        if (!ais_range_project(dist_m, range_m, &fraction)) continue;
        tgt.dist_m = dist_m;
        if (!tgt.lost) visible_count++;
        g_ais_draw[in_range++] = tgt;   // compact in place (in_range <= t)
    }
    std::sort(g_ais_draw, g_ais_draw + in_range,
              [](const AisDrawTarget& a, const AisDrawTarget& b) { return a.dist_m < b.dist_m; });
    int shown = std::min(in_range, AIS_MAX_DRAWN);

    ais_select::Plotted* plotted = a_plotted[n];
    size_t plot_count = 0;
    const ais_vector::Plot vector_plot = {DISPLAY_CX, DISPLAY_CY, PLOT_RADIUS, range_m, rot,
                                          (float)ais_vector::horizon(range_id).seconds, TARGET_SIZE};
    static const ais_vector::Vector no_vector = {};
    for (int t = 0; t < AIS_MAX_DRAWN; t++) {
        lv_obj_t* ln = a_tgt_line[n][t];
        if (t >= shown) {
            set_shown(ln, false);
            set_vector(n, t, no_vector);
            continue;
        }
        const AisDrawTarget& tg = g_ais_draw[t];
        float brg = bearing_deg(own_lat, own_lon, tg.lat, tg.lon);
        float rel_rad = (brg - rot) * DEG_TO_RAD;
        float r_px = (tg.dist_m / range_m) * PLOT_RADIUS;
        int tx = DISPLAY_CX + (int)(r_px * sinf(rel_rad));
        int ty = DISPLAY_CY - (int)(r_px * cosf(rel_rad));

        // Triangle pointing along the target's COG (head-up)
        float ta = ((isfinite(tg.cog) ? tg.cog : 0.0f) - rot) * DEG_TO_RAD;
        int bx  = tx + (int)(TARGET_SIZE * sinf(ta));
        int by  = ty - (int)(TARGET_SIZE * cosf(ta));
        int plx = tx + (int)(TARGET_SIZE * 0.5f * sinf(ta + 2.4f));
        int ply = ty - (int)(TARGET_SIZE * 0.5f * cosf(ta + 2.4f));
        int srx = tx + (int)(TARGET_SIZE * 0.5f * sinf(ta - 2.4f));
        int sry = ty - (int)(TARGET_SIZE * 0.5f * cosf(ta - 2.4f));
        int mx = std::min({bx, plx, srx}), my = std::min({by, ply, sry});
        lv_point_t pts[4] = {
            {(lv_coord_t)(bx - mx),  (lv_coord_t)(by - my)},
            {(lv_coord_t)(plx - mx), (lv_coord_t)(ply - my)},
            {(lv_coord_t)(srx - mx), (lv_coord_t)(sry - my)},
            {(lv_coord_t)(bx - mx),  (lv_coord_t)(by - my)}};
        if (memcmp(pts, a_tgt_pts[n][t], sizeof(pts)) != 0) {
            lv_obj_invalidate(ln);   // clear the old shape
            memcpy(a_tgt_pts[n][t], pts, sizeof(pts));
            lv_line_set_points(ln, a_tgt_pts[n][t], 4);
        }
        lv_obj_set_pos(ln, mx, my);
        // Lost targets (no position for 6 min) are orange until removed
        lv_color_t col = tg.lost ? col_lost() : motion_color(tg.motion);
        if (a_tgt_col[n][t] != col.full) {
            lv_obj_set_style_line_color(ln, col, 0);
            a_tgt_col[n][t] = col.full;
        }
        set_shown(ln, true);
        set_vector(n, t, ais_vector::project(vector_plot, tx, ty, tg.motion, tg.lost, tg.cog, tg.sog));

        // Name under the triangle (shown below for the nearest ones)
        char id[12];
        snprintf(id, sizeof(id), "%lu", (unsigned long)tg.mmsi);
        canvas_label_if_changed(a_tgt_name[n][t], tg.name[0] ? tg.name : id);
        lv_obj_set_pos(a_tgt_name[n][t], tx - DISPLAY_CX, ty + TARGET_SIZE + 2);

        if (plotted)
            plotted[plot_count++] = {tg.mmsi, (int16_t)tx, (int16_t)ty, tg.dist_m,
                                     tg.motion == ais::Motion::Moving, tg.lost};
    }

    // ── Selected vessel: keep it, or pick another if it has gone ───────────
    AisInfo& info = a_info[n];
    int sel = -1;
    if (info.open && plot_count) {
        sel = info.mmsi ? ais_select::find(plotted, plot_count, info.mmsi) : -1;
        if (sel < 0) sel = info.mmsi ? ais_select::replacement(plotted, plot_count, info.last_range_m)
                                     : ais_select::default_pick(plotted, plot_count);
    }
    for (int c = 0; c < 4; ++c) {
        if (sel >= 0) {
            int x = plotted[sel].x + bracket_sx[c] * SELECT_BOX;
            int y = plotted[sel].y + bracket_sy[c] * SELECT_BOX;
            lv_obj_set_pos(a_bracket[n][c], x - (bracket_sx[c] > 0 ? SELECT_ARM : 0),
                                            y - (bracket_sy[c] > 0 ? SELECT_ARM : 0));
        }
        set_shown(a_bracket[n][c], sel >= 0);
    }

    // Name the nearest AIS_MAX_NAMES, so a busy plot doesn't fill with text.
    // No names while the info card is open: it names the selected vessel.
    for (int t = 0; t < AIS_MAX_DRAWN; t++)
        set_shown(a_tgt_name[n][t], !info.open && t < shown && t < AIS_MAX_NAMES);

    // ── Info labels ──────────────────────────────────────────────────────────
    char buf[24];
    canvas_label_if_changed(a_range_lbl[n], range->label);
    canvas_label_if_changed(a_vect_lbl[n], ais_vector::horizon(range_id).label);
    snprintf(buf, sizeof(buf), "TGT: %d", visible_count);
    canvas_label_if_changed(a_tgt_lbl[n], buf);
    char sog_text[16];
    fmt_speed(sog_text, sizeof(sog_text), own_sog);
    snprintf(buf, sizeof(buf), isfinite(own_sog) ? "SOG %s" : "SOG ---", sog_text);
    canvas_label_if_changed(a_sog_lbl[n], buf);
    if (isnan(own_cog)) snprintf(buf, sizeof(buf), "COG ---");
    else                snprintf(buf, sizeof(buf), "COG %03.0f\xc2\xb0", own_cog);
    canvas_label_if_changed(a_cog_lbl[n], buf);

    // ── Info box: card data, then the nearest-first list for the arrows ─────
    if (info.open) {
        if (sel >= 0) {
            info.mmsi = plotted[sel].mmsi;
            info.last_range_m = plotted[sel].range_m;
        }
        // plotted[i] is g_ais_draw[i], already nearest first
        ais_card_update(n, sel, sel + 1, (int)plot_count, own_lat, own_lon, own_cog, own_sog);
        a_card_vel[n] = vel;
    }
    a_plotted_count[n] = plotted ? plot_count : 0;
    ais_info_show(n);

    Lvgl_RecordRender(true, (uint32_t)esp_timer_get_time() - render_start);
}

// ─── Public: Destroy ─────────────────────────────────────────────────────────
void ais_display_destroy(int n) {
    if (n < 0 || n >= NUM_SCREENS) return;

    if (a_bg[n]) { lv_obj_del(a_bg[n]); a_bg[n] = NULL; }   // deletes all children
    a_touch[n] = NULL;
    a_range_lbl[n] = NULL;
    a_vect_lbl[n] = NULL;
    a_sog_lbl[n] = NULL;
    a_cog_lbl[n] = NULL;
    a_tgt_lbl[n] = NULL;
    a_north[n] = NULL;
    a_zoom_btn[n][0] = a_zoom_btn[n][1] = NULL;
    for (int r = 0; r < AIS_MAX_RINGS; r++) a_ring[n][r] = NULL;
    a_ring_range[n] = -1;
    for (auto& b : a_bracket[n]) b = NULL;
    if (a_tgt_line && a_tgt_name)
        for (int t = 0; t < AIS_MAX_DRAWN; t++) { a_tgt_line[n][t] = NULL; a_tgt_name[n][t] = NULL; }
    if (a_vec_line && a_vec_mark)
        for (int t = 0; t < AIS_MAX_DRAWN; t++) { a_vec_line[n][t] = NULL; a_vec_mark[n][t] = NULL; }
    a_swipe[n] = NULL;
    a_info_btn[n] = a_card[n] = a_prev_btn[n] = a_next_btn[n] = NULL;
    a_card_title[n] = a_card_status[n] = a_card_count[n] = NULL;
    for (auto& v : a_card_val[n]) v = NULL;
    free(a_plotted[n]);  // psram_array uses heap_caps_calloc/calloc; both free() safely
    a_plotted[n] = NULL;
    a_plotted_count[n] = 0;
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
    http.useHTTP10(true);   // no chunked encoding, so the reply can be parsed off the connection
    http.begin(url);
    int httpCode = http.GET();
    if (httpCode != 200) {
        http.end();
        g_ais_fail_count++;
        if (g_ais_fail_count == 1) Serial.printf("[AIS] vessels fetch failed (%d), backing off\n", httpCode);
        return;
    }

    // Parse straight off the connection, keeping only what the plot needs.
    // The full list is often 100 KB or more, nearly all of it our own vessel's
    // data, and nested deeper than ArduinoJson's default limit of 10 levels
    // (e.g. notifications.electrical.ac.shore.phase.A.current.values...).
    // The speed's timestamp and source are kept for motion confirmation.
    JsonDocument filter;
    filter["*"]["navigation"]["position"]["value"] = true;
    filter["*"]["navigation"]["position"]["latitude"] = true;
    filter["*"]["navigation"]["position"]["longitude"] = true;
    filter["*"]["navigation"]["courseOverGroundTrue"]["value"] = true;
    filter["*"]["navigation"]["speedOverGround"]["value"] = true;
    filter["*"]["navigation"]["speedOverGround"]["timestamp"] = true;
    filter["*"]["navigation"]["speedOverGround"]["$source"] = true;
    filter["*"]["name"] = true;

    BasicJsonDocument<PsramAllocatorAis> doc(16384);
    DeserializationError err = deserializeJson(doc, http.getStream(),
                                               DeserializationOption::Filter(filter),
                                               DeserializationOption::NestingLimit(40));
    http.end();
    if (err) {
        g_ais_fail_count++;   // back off rather than retry a bad reply every 5 s
        if (g_ais_fail_count == 1) Serial.printf("[AIS] vessels parse error: %s\n", err.c_str());
        return;
    }
    if (!doc.is<JsonObject>()) {
        Serial.println("[AIS] Expected a vessel object; keeping the previous snapshot");
        return;
    }

    // Success — reset failure tracking
    g_ais_fail_count = 0;
    g_ais_self_key_failed = false;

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
