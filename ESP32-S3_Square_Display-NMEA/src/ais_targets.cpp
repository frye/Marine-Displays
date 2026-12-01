#include "ais_targets.h"

#include <math.h>
#include <string.h>

namespace ais {

namespace {
// The haversine term is monotonic with distance and handles the date line.
float distance_sq(float lat1, float lon1, float lat2, float lon2) {
    const float k = 0.017453292f;
    float dlat = sinf((lat2 - lat1) * 0.5f * k);
    float dlon = sinf((lon2 - lon1) * 0.5f * k);
    return dlat * dlat + cosf(lat1 * k) * cosf(lat2 * k) * dlon * dlon;
}

bool valid_position(float lat, float lon) {
    return isfinite(lat) && isfinite(lon) && fabsf(lat) <= 90 && fabsf(lon) <= 180;
}
}  // namespace

TargetStore::TargetStore(Target* slots, size_t capacity)
    : slots_(slots), capacity_(slots ? capacity : 0) {
    clear();
}

void TargetStore::clear() {
    for (size_t i = 0; i < capacity_; ++i) slots_[i].mmsi = 0;
    ++revision_;
}

void TargetStore::reset(Target& t, uint32_t mmsi) {
    memset(&t, 0, sizeof(t));
    t.mmsi = mmsi;
    t.lat = t.lon = t.cog = t.sog = NAN;
}

Target* TargetStore::find(uint32_t mmsi) {
    for (size_t i = 0; i < capacity_; ++i)
        if (slots_[i].mmsi == mmsi) return &slots_[i];
    return nullptr;
}

Target* TargetStore::free_slot() { return find(0); }

Target* TargetStore::oldest_without_position() {
    Target* best = nullptr;
    for (size_t i = 0; i < capacity_; ++i) {
        Target& t = slots_[i];
        if (t.mmsi && !t.has_position && (!best || (int32_t)(t.seen_ms - best->seen_ms) < 0)) best = &t;
    }
    return best;
}

bool TargetStore::expired(const Target& t, uint32_t now) const {
    uint32_t since = t.has_position ? t.position_ms : t.seen_ms;
    return !t.snapshot && now - since >= REMOVE_AFTER_MS;
}

State TargetStore::state(const Target& t, uint32_t now) const {
    if (!t.mmsi || expired(t, now)) return State::Expired;
    if (!t.snapshot && t.has_position && now - t.position_ms >= LOST_AFTER_MS) return State::Lost;
    return State::Active;
}

size_t TargetStore::count() const {
    size_t n = 0;
    for (size_t i = 0; i < capacity_; ++i) n += slots_[i].mmsi != 0;
    return n;
}

bool TargetStore::prune(uint32_t now) {
    bool removed = false;
    for (size_t i = 0; i < capacity_; ++i) {
        if (slots_[i].mmsi && expired(slots_[i], now)) { slots_[i].mmsi = 0; removed = true; }
    }
    if (removed) ++revision_;
    return removed;
}

bool TargetStore::update_position(uint32_t mmsi, float lat, float lon, float cog, float sog,
                                  uint32_t now, float own_lat, float own_lon, bool snapshot) {
    if (!capacity_ || !mmsi || !valid_position(lat, lon)) return false;
    Target* t = find(mmsi);
    if (t && expired(*t, now)) {
        t->mmsi = 0;
        t = nullptr;
    }
    if (!t) {
        prune(now);
        t = free_slot();
        if (!t) t = oldest_without_position();
        if (!t && valid_position(own_lat, own_lon)) {
            float worst = distance_sq(own_lat, own_lon, lat, lon);
            for (size_t i = 0; i < capacity_; ++i) {
                float d = distance_sq(own_lat, own_lon, slots_[i].lat, slots_[i].lon);
                if (d > worst) { worst = d; t = &slots_[i]; }
            }
        } else if (!t) {
            // Without own position, distance is unknown: replace the stalest.
            t = &slots_[0];
            for (size_t i = 1; i < capacity_; ++i)
                if ((int32_t)(slots_[i].position_ms - t->position_ms) < 0) t = &slots_[i];
        }
        if (!t) return false;
        reset(*t, mmsi);
    }
    t->lat = lat;
    t->lon = lon;
    t->cog = cog;
    t->sog = sog;
    t->has_position = true;
    t->snapshot = snapshot;
    t->position_ms = t->seen_ms = now;
    ++revision_;
    return true;
}

bool TargetStore::update_name(uint32_t mmsi, const char* name, uint32_t now) {
    if (!capacity_ || !mmsi || !name || !name[0]) return false;
    Target* t = find(mmsi);
    if (t && expired(*t, now)) {
        t->mmsi = 0;
        t = nullptr;
    }
    if (!t) {
        prune(now);
        t = free_slot();
        if (!t) t = oldest_without_position();
        if (!t) return false;
        reset(*t, mmsi);
    }
    t->seen_ms = now;
    if (strncmp(t->name, name, sizeof(t->name) - 1) != 0) {
        strncpy(t->name, name, sizeof(t->name) - 1);
        t->name[sizeof(t->name) - 1] = '\0';
        ++revision_;
    }
    return true;
}

}  // namespace ais
