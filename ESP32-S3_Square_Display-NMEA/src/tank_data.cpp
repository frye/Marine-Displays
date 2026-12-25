// tank_data.cpp — tank levels per fluid type and instance, history and names.

#include "tank_data.h"
#include "psram_alloc.h"
#include "signalk_config.h"   // NUM_SCREENS
#include "screen_config_c_api.h"
#include <Preferences.h>
#include <freertos/semphr.h>
#include <math.h>
#include <nvs.h>

typedef struct {
    bool     used;
    uint8_t  type, inst;
    float    level, capacity_m3;
    uint32_t rx_ms;
    bool     has_rx_time;
    uint16_t head, count;      // history ring
    uint8_t  hist[TANK_HIST_LEN];
} TankEntry;

static TankEntry* g_tanks = psram_array<TankEntry>(TANK_MAX_SEEN);
// The N2K task writes while the loop task reads; held only around RAM copies.
static portMUX_TYPE g_tank_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t g_next_sample_ms = 0;
static uint32_t g_reset_id = 0;
static bool g_dirty = false;

struct SavedTank {
    uint8_t present, type, inst, reserved;
    float level, capacity_m3;  // 0 capacity means unknown
};
static_assert(sizeof(SavedTank) == 12, "Tank snapshot layout changed");
using TankSnapshot = SavedTank[TANK_MAX_SEEN];
static TankSnapshot g_saved;
static constexpr char READING_NS[] = "tank_readings";
static constexpr char READING_KEY[] = "snapshot_v1";
static constexpr uint32_t SAVE_INTERVAL_MS = 60000;
// Serializes flash operations and reset with checkpointing, not with NMEA reception.
static StaticSemaphore_t g_storage_mutex_buf;
static SemaphoreHandle_t g_storage_mutex = nullptr;
static bool g_save_attempted = false;
static uint32_t g_last_save_ms = 0;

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

static int rounded_level(float level) {
    return lroundf(constrain(level, 0.0f, 1.0f) * 100.0f);
}

void tank_data_load() {
    g_storage_mutex = xSemaphoreCreateMutexStatic(&g_storage_mutex_buf);
    if (!g_tanks || !g_storage_mutex) {
        Serial.println("[TANKS] Reading storage initialization failed");
        return;
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_open(READING_NS, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return;
    TankSnapshot snapshot{};
    if (err == ESP_OK) {
        size_t size = sizeof(snapshot);
        err = nvs_get_blob(handle, READING_KEY, snapshot, &size);
        nvs_close(handle);
        if (err == ESP_ERR_NVS_NOT_FOUND) return;
        if (err == ESP_OK && size != sizeof(snapshot)) err = ESP_ERR_INVALID_SIZE;
    }
    if (err != ESP_OK) {
        Serial.printf("[TANKS] Readings load failed: %s\n", esp_err_to_name(err));
        return;
    }
    for (const SavedTank& r : snapshot) {
        if (r.present > 1 || (r.present && (r.type >= TANK_TYPE_COUNT || r.inst > 252
                || !isfinite(r.level) || r.level < 0 || r.level > 1
                || !isfinite(r.capacity_m3) || r.capacity_m3 < 0))) {
            Serial.println("[TANKS] Invalid saved readings");
            return;
        }
    }
    for (int i = 0; i < TANK_MAX_SEEN; i++) {
        const SavedTank& r = snapshot[i];
        if (!r.present) continue;
        TankEntry& e = g_tanks[i];
        e.used = true;
        e.type = r.type;
        e.inst = r.inst;
        e.level = r.level;
        e.capacity_m3 = r.capacity_m3 > 0 ? r.capacity_m3 : NAN;
    }
    memcpy(g_saved, snapshot, sizeof(g_saved));
}

static void save_readings(uint32_t now) {
    if (!g_storage_mutex || xSemaphoreTake(g_storage_mutex, 0) != pdTRUE) return;
    if (g_save_attempted && age_since(now, g_last_save_ms) < SAVE_INTERVAL_MS) {
        xSemaphoreGive(g_storage_mutex);
        return;
    }

    TankSnapshot snapshot{};
    portENTER_CRITICAL(&g_tank_mux);
    const bool dirty = g_dirty;
    if (dirty) {
        g_dirty = false;
        for (int i = 0; i < TANK_MAX_SEEN; i++) {
            const TankEntry& e = g_tanks[i];
            if (e.used && isfinite(e.level))
                snapshot[i] = {1, e.type, e.inst, 0, e.level,
                               isfinite(e.capacity_m3) ? e.capacity_m3 : 0.0f};
        }
    }
    portEXIT_CRITICAL(&g_tank_mux);

    bool changed = false;
    if (dirty) {
        for (int i = 0; i < TANK_MAX_SEEN && !changed; i++) {
            const SavedTank& a = snapshot[i];
            const SavedTank& b = g_saved[i];
            changed = a.present != b.present || (a.present &&
                (a.type != b.type || a.inst != b.inst || a.capacity_m3 != b.capacity_m3
                 || rounded_level(a.level) != rounded_level(b.level)));
        }
    }
    if (changed) {
        g_save_attempted = true;
        g_last_save_ms = now;
        nvs_handle_t handle;
        esp_err_t err = nvs_open(READING_NS, NVS_READWRITE, &handle);
        if (err == ESP_OK) {
            err = nvs_set_blob(handle, READING_KEY, snapshot, sizeof(snapshot));
            if (err == ESP_OK) err = nvs_commit(handle);
            nvs_close(handle);
        }
        if (err == ESP_OK) {
            memcpy(g_saved, snapshot, sizeof(g_saved));
        } else {
            portENTER_CRITICAL(&g_tank_mux);
            g_dirty = true;
            portEXIT_CRITICAL(&g_tank_mux);
            Serial.printf("[TANKS] Readings save failed: %s\n", esp_err_to_name(err));
        }
    }
    xSemaphoreGive(g_storage_mutex);
}

bool tank_data_reset() {
    if (!g_tanks || !g_storage_mutex) {
        Serial.println("[TANKS] Reading storage unavailable");
        return false;
    }
    xSemaphoreTake(g_storage_mutex, portMAX_DELAY);
    nvs_handle_t handle;
    esp_err_t err = nvs_open(READING_NS, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_erase_key(handle, READING_KEY);
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
        else if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err == ESP_OK) {
        portENTER_CRITICAL(&g_tank_mux);
        memset(g_tanks, 0, sizeof(TankEntry) * TANK_MAX_SEEN);
        g_dirty = false;
        ++g_reset_id;
        portEXIT_CRITICAL(&g_tank_mux);
        memset(g_saved, 0, sizeof(g_saved));
        g_save_attempted = false;
    } else {
        Serial.printf("[TANKS] Readings reset failed: %s\n", esp_err_to_name(err));
    }
    xSemaphoreGive(g_storage_mutex);
    return err == ESP_OK;
}

static void push_sample(TankEntry& e, uint32_t now) {
    uint8_t v = TANK_HIST_NONE;
    if (e.has_rx_time && age_since(now, e.rx_ms) <= TANK_STALE_MS)
        v = rounded_level(e.level);
    e.hist[e.head] = v;
    e.head = (e.head + 1) % TANK_HIST_LEN;
    if (e.count < TANK_HIST_LEN) e.count++;
}

void tank_data_note(uint8_t type, uint8_t inst, float level, float capacity_m3) {
    if (!g_tanks || type >= TANK_TYPE_COUNT || inst > 252) return;
    const bool valid_level = isfinite(level) && level >= 0.0f && level <= 1.0f;
    const bool valid_capacity = isfinite(capacity_m3) && capacity_m3 > 0;
    if (!valid_level && !valid_capacity) return;
    portENTER_CRITICAL(&g_tank_mux);
    const uint32_t now = millis();
    TankEntry* e = find_entry(type, inst);
    if (!e) {
        for (int i = 0; i < TANK_MAX_SEEN && !e; i++)
            if (!g_tanks[i].used) e = &g_tanks[i];
        // A capacity-only frame must not evict another tank's last level.
        for (int i = 0; i < TANK_MAX_SEEN && !e && valid_level; i++)
            if (!g_tanks[i].has_rx_time) e = &g_tanks[i];
        if (e) {
            memset(e, 0, sizeof(*e));
            e->used = true;
            e->type = type;
            e->inst = inst;
            e->level = e->capacity_m3 = NAN;
        }
    }
    if (e) {
        if (valid_level) {
            if (isnan(e->level) || rounded_level(e->level) != rounded_level(level)) g_dirty = true;
            e->level = level;
            e->rx_ms = now;
            e->has_rx_time = true;
            if (!e->count) push_sample(*e, now);
        }
        if (valid_capacity && e->capacity_m3 != capacity_m3) {
            e->capacity_m3 = capacity_m3;
            if (isfinite(e->level)) g_dirty = true;
        }
    }
    portEXIT_CRITICAL(&g_tank_mux);
}

bool tank_data_get(const char* path, TankReading* out) {
    uint8_t type, inst;
    if (!tank_parse_path(path, &type, &inst)) return false;
    TankReading r = { type, inst, NAN, NAN, UINT32_MAX, 0 };
    portENTER_CRITICAL(&g_tank_mux);
    const uint32_t now = millis();
    r.reset_id = g_reset_id;
    if (TankEntry* e = find_entry(type, inst)) {
        r.level = e->level;
        r.capacity_m3 = e->capacity_m3;
        if (e->has_rx_time) r.age_ms = age_since(now, e->rx_ms);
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
    static uint32_t last_check_ms = 0;
    uint32_t now = millis();
    if (now - last_check_ms >= 250) {
        last_check_ms = now;
        save_readings(now);
    }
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
        if (g_tanks[i].has_rx_time && age_since(now, g_tanks[i].rx_ms) > TANK_STALE_MS)
            g_tanks[i].has_rx_time = false;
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
