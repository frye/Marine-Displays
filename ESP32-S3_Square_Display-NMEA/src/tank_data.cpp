// tank_data.cpp — tank levels per fluid type and instance, history and names.

#include "tank_data.h"
#include "psram_alloc.h"
#include "signalk_config.h"   // NUM_SCREENS
#include "screen_config_c_api.h"
#include <Preferences.h>
#include <math.h>

typedef struct {
    bool     used;
    uint8_t  type, inst;
    float    level, capacity_m3;
    uint32_t rx_ms;            // millis() of the last level, 0 = none recently
    uint16_t head, count;      // history ring
    uint8_t  hist[TANK_HIST_LEN];
} TankEntry;

static TankEntry* g_tanks = psram_array<TankEntry>(TANK_MAX_SEEN);
// The N2K task writes while the loop task reads; held only around RAM copies.
static portMUX_TYPE g_tank_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t g_next_sample_ms = 0;

static const char* const TYPE_NAMES[TANK_TYPE_COUNT] = {
    "Fuel", "Fresh water", "Gray water", "Live well", "Oil", "Black water", "Gasoline"
};
static const char* const TYPE_SHORT[TANK_TYPE_COUNT] = {
    "FUEL", "FRESH", "GRAY", "LIVE WELL", "OIL", "BLACK", "GAS"
};

const char* tank_type_name(uint8_t type)  { return type < TANK_TYPE_COUNT ? TYPE_NAMES[type] : "Tank"; }
const char* tank_type_short(uint8_t type) { return type < TANK_TYPE_COUNT ? TYPE_SHORT[type] : "TANK"; }
bool tank_type_warns_high(uint8_t type)   { return type == TANK_GRAY || type == TANK_BLACK; }

bool tank_parse_path(const char* path, uint8_t* type, uint8_t* inst) {
    if (!path || strncmp(path, "tank:", 5) != 0) return false;
    unsigned t, i;
    char extra;
    if (sscanf(path + 5, "%u:%u%c", &t, &i, &extra) != 2) return false;
    if (t >= TANK_TYPE_COUNT || i > 252) return false;
    if (type) *type = (uint8_t)t;
    if (inst) *inst = (uint8_t)i;
    return true;
}

String tank_make_path(uint8_t type, uint8_t inst) {
    return "tank:" + String(type) + ":" + String(inst);
}

// Call with g_tank_mux held
static TankEntry* find_entry(uint8_t type, uint8_t inst) {
    if (!g_tanks) return nullptr;
    for (int i = 0; i < TANK_MAX_SEEN; i++)
        if (g_tanks[i].used && g_tanks[i].type == type && g_tanks[i].inst == inst) return &g_tanks[i];
    return nullptr;
}

// ms since rx. Both are read with g_tank_mux held, so rx is never after now and
// unsigned arithmetic stays right across the millis() wrap.
static uint32_t age_since(uint32_t now, uint32_t rx) {
    return now - rx;
}

static void push_sample(TankEntry& e, uint32_t now) {
    uint8_t v = TANK_HIST_NONE;
    if (e.rx_ms && age_since(now, e.rx_ms) <= TANK_STALE_MS && !isnan(e.level))
        v = (uint8_t)lroundf(constrain(e.level, 0.0f, 1.0f) * 100.0f);
    e.hist[e.head] = v;
    e.head = (e.head + 1) % TANK_HIST_LEN;
    if (e.count < TANK_HIST_LEN) e.count++;
}

void tank_data_note(uint8_t type, uint8_t inst, float level, float capacity_m3) {
    if (!g_tanks || type >= TANK_TYPE_COUNT) return;
    portENTER_CRITICAL(&g_tank_mux);
    const uint32_t now = millis();
    TankEntry* e = find_entry(type, inst);
    bool is_new = false;
    if (!e) {
        for (int i = 0; i < TANK_MAX_SEEN && !e; i++)
            if (!g_tanks[i].used) e = &g_tanks[i];
        // Table full: reuse a tank that has gone quiet (its rx_ms is cleared once stale)
        for (int i = 0; i < TANK_MAX_SEEN && !e; i++)
            if (g_tanks[i].rx_ms == 0) e = &g_tanks[i];
        if (e) {
            memset(e, 0, sizeof(*e));
            e->used = true;
            e->type = type;
            e->inst = inst;
            e->level = e->capacity_m3 = NAN;
            is_new = true;
        }
    }
    if (e) {
        if (!isnan(level)) { e->level = level; e->rx_ms = now ? now : 1; }
        if (!isnan(capacity_m3) && capacity_m3 > 0) e->capacity_m3 = capacity_m3;
        // First sample straight away, so the chart doesn't start empty
        if (is_new && !isnan(level)) push_sample(*e, now);
    }
    portEXIT_CRITICAL(&g_tank_mux);
}

bool tank_data_get(const char* path, TankReading* out) {
    uint8_t type, inst;
    if (!tank_parse_path(path, &type, &inst)) return false;
    TankReading r = { type, inst, NAN, NAN, UINT32_MAX };
    portENTER_CRITICAL(&g_tank_mux);
    const uint32_t now = millis();
    if (TankEntry* e = find_entry(type, inst)) {
        r.level = e->level;
        r.capacity_m3 = e->capacity_m3;
        if (e->rx_ms) r.age_ms = age_since(now, e->rx_ms);
    }
    portEXIT_CRITICAL(&g_tank_mux);
    if (out) *out = r;
    return true;
}

int tank_data_history(const char* path, uint8_t* out, int max) {
    uint8_t type, inst;
    if (!out || max <= 0 || !tank_parse_path(path, &type, &inst)) return 0;
    int n = 0;
    portENTER_CRITICAL(&g_tank_mux);
    if (TankEntry* e = find_entry(type, inst)) {
        n = e->count < max ? e->count : max;
        int start = (e->head + TANK_HIST_LEN - n) % TANK_HIST_LEN;
        for (int i = 0; i < n; i++) out[i] = e->hist[(start + i) % TANK_HIST_LEN];
    }
    portEXIT_CRITICAL(&g_tank_mux);
    return n;
}

void tank_data_service() {
    if (!g_tanks) return;
    uint32_t now = millis();
    if (g_next_sample_ms == 0) g_next_sample_ms = now + TANK_HIST_STEP_MS;
    if ((int32_t)(now - g_next_sample_ms) < 0) return;
    g_next_sample_ms += TANK_HIST_STEP_MS;
    if ((int32_t)(now - g_next_sample_ms) >= 0) g_next_sample_ms = now + TANK_HIST_STEP_MS;  // after a long stall
    portENTER_CRITICAL(&g_tank_mux);
    now = millis();
    for (int i = 0; i < TANK_MAX_SEEN; i++) {
        if (!g_tanks[i].used) continue;
        push_sample(g_tanks[i], now);
        // Forget the time of a stale level, so it stays stale once millis() wraps
        if (g_tanks[i].rx_ms && age_since(now, g_tanks[i].rx_ms) > TANK_STALE_MS) g_tanks[i].rx_ms = 0;
    }
    portEXIT_CRITICAL(&g_tank_mux);
}

int tank_data_seen(uint8_t* types, uint8_t* insts, int max) {
    int n = 0;
    if (!g_tanks) return 0;
    portENTER_CRITICAL(&g_tank_mux);
    for (int i = 0; i < TANK_MAX_SEEN && n < max; i++) {
        if (!g_tanks[i].used) continue;
        types[n] = g_tanks[i].type;
        insts[n] = g_tanks[i].inst;
        n++;
    }
    portEXIT_CRITICAL(&g_tank_mux);
    return n;
}

// ── Names ───────────────────────────────────────────────────────────────────
// NVS namespace "tanks", one key per screen ("n0".."n4"), the 6 names joined by \x1f.
static const char* NAMES_NS = "tanks";
static String (*g_names)[TANK_SLOTS] = nullptr;

static void load_names() {
    if (g_names) return;
    g_names = new String[NUM_SCREENS][TANK_SLOTS];
    Preferences p;
    if (!p.begin(NAMES_NS, true)) return;
    for (int s = 0; s < NUM_SCREENS; s++) {
        String key = "n" + String(s);
        if (!p.isKey(key.c_str())) continue;
        String v = p.getString(key.c_str(), "");
        int start = 0;
        for (int i = 0; i < TANK_SLOTS && start <= (int)v.length(); i++) {
            int end = v.indexOf('\x1f', start);
            if (end < 0) end = v.length();
            g_names[s][i] = v.substring(start, end);
            start = end + 1;
        }
    }
    p.end();
}

const char* tank_name_get(int screen, int slot) {
    if (screen < 0 || screen >= NUM_SCREENS || slot < 0 || slot >= TANK_SLOTS) return "";
    load_names();
    return g_names[screen][slot].c_str();
}

void tank_names_set(int screen, const String names[TANK_SLOTS]) {
    if (screen < 0 || screen >= NUM_SCREENS) return;
    load_names();
    bool changed = false;
    String joined, clean[TANK_SLOTS];
    for (int i = 0; i < TANK_SLOTS; i++) {
        String v = names[i];
        v.replace("\x1f", "");
        v.replace("\r", "");
        v.replace("\n", "");
        v.trim();
        if (v.length() > 24) v = v.substring(0, 24);
        if (v != g_names[screen][i]) changed = true;
        clean[i] = v;
        if (i) joined += '\x1f';
        joined += v;
    }
    if (!changed) return;
    Preferences p;
    if (!p.begin(NAMES_NS, false)) return;
    const bool ok = p.putString(("n" + String(screen)).c_str(), joined) == joined.length();
    p.end();
    // Only cache what was saved, so a failed save is retried next time
    if (ok)
        for (int i = 0; i < TANK_SLOTS; i++) g_names[screen][i] = clean[i];
}

// ── Full / empty levels ─────────────────────────────────────────────────────
// Same namespace, one 6-byte key per screen ("a0".."a4").
static uint8_t (*g_alarms)[TANK_SLOTS] = nullptr;

static void load_alarms() {
    if (g_alarms) return;
    g_alarms = new uint8_t[NUM_SCREENS][TANK_SLOTS]();
    Preferences p;
    if (!p.begin(NAMES_NS, true)) return;
    for (int s = 0; s < NUM_SCREENS; s++) {
        String key = "a" + String(s);
        if (p.getBytesLength(key.c_str()) == TANK_SLOTS) p.getBytes(key.c_str(), g_alarms[s], TANK_SLOTS);
    }
    p.end();
}

uint8_t tank_alarm_get(int screen, int slot) {
    if (screen < 0 || screen >= NUM_SCREENS || slot < 0 || slot >= TANK_SLOTS) return 0;
    load_alarms();
    uint8_t v = g_alarms[screen][slot];
    return v <= 99 ? v : 0;
}

void tank_alarms_set(int screen, const uint8_t levels[TANK_SLOTS]) {
    if (screen < 0 || screen >= NUM_SCREENS) return;
    load_alarms();
    uint8_t v[TANK_SLOTS];
    for (int i = 0; i < TANK_SLOTS; i++) v[i] = levels[i] <= 99 ? levels[i] : 0;
    if (memcmp(v, g_alarms[screen], TANK_SLOTS) == 0) return;
    Preferences p;
    if (!p.begin(NAMES_NS, false)) return;
    const bool ok = p.putBytes(("a" + String(screen)).c_str(), v, TANK_SLOTS) == TANK_SLOTS;
    p.end();
    if (ok) memcpy(g_alarms[screen], v, TANK_SLOTS);
}

TankPalette tank_palette_get(int screen) {
    TankPalette palette = tank_default_palette;
    Preferences p;
    if (!p.begin(NAMES_NS, true)) return palette;
    const String key = "c" + String(screen);
    if (p.isKey(key.c_str())) {
        TankPalette saved;
        if (p.getBytes(key.c_str(), saved.rgb, sizeof(saved.rgb)) == sizeof(saved.rgb)) {
            for (int i = 0; i < TANK_COLOR_COUNT; ++i)
                if (saved.rgb[i] <= 0xFFFFFF) palette.rgb[i] = saved.rgb[i];
        }
    }
    p.end();
    return palette;
}

bool tank_palette_set(int screen, const TankPalette& palette) {
    Preferences p;
    if (!p.begin(NAMES_NS, false)) return false;
    const String key = "c" + String(screen);
    const bool saved = p.putBytes(key.c_str(), palette.rgb, sizeof(palette.rgb)) == sizeof(palette.rgb);
    p.end();
    return saved;
}

String tank_display_name(int screen, int slot, const char* path) {
    const char* n = tank_name_get(screen, slot);
    if (n[0]) return String(n);
    uint8_t type, inst;
    if (!tank_parse_path(path, &type, &inst)) return "TANK";
    return String(tank_type_short(type)) + " " + String(inst + 1);
}
