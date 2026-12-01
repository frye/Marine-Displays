#include "ais_targets.h"

#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

namespace ais {

float speed_knots(float ms) {
    return isfinite(ms) && ms >= 0 ? ms * (3600.0f / 1852.0f) : NAN;
}

uint64_t observation_time_ms(const char* s) {
    if (!s || strlen(s) < 20) return 0;
    const int separators[] = {4, 7, 10, 13, 16};
    const char expected[] = {'-', '-', 'T', ':', ':'};
    for (int i = 0; i < 5; ++i) if (s[separators[i]] != expected[i]) return 0;
    for (int i = 0; i < 19; ++i) {
        if (i == 4 || i == 7 || i == 10 || i == 13 || i == 16) continue;
        if (s[i] < '0' || s[i] > '9') return 0;
    }
    int year, month, day, hour, minute, second;
    if (sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d", &year, &month, &day, &hour, &minute, &second) != 6)
        return 0;
    bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    const int days_in_month[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (year < 1970 || month < 1 || month > 12 || day < 1
        || day > days_in_month[month - 1] + (month == 2 && leap)
        || hour > 23 || minute > 59 || second > 59) return 0;
    const char* p = s + 19;
    unsigned ms = 0;
    if (*p == '.') {
        ++p;
        if (*p < '0' || *p > '9') return 0;
        unsigned place = 100;
        while (*p >= '0' && *p <= '9') {
            ms += (*p++ - '0') * place;
            place /= 10;
        }
    }
    int offset = 0;
    if (*p == 'Z' && p[1] == '\0') {
        // UTC
    } else if ((*p == '+' || *p == '-') && strlen(p) == 6 && p[3] == ':'
               && p[1] >= '0' && p[1] <= '9' && p[2] >= '0' && p[2] <= '9'
               && p[4] >= '0' && p[4] <= '9' && p[5] >= '0' && p[5] <= '9') {
        int h = (p[1] - '0') * 10 + p[2] - '0';
        int m = (p[4] - '0') * 10 + p[5] - '0';
        if (h > 23 || m > 59) return 0;
        offset = (h * 60 + m) * (*p == '+' ? 1 : -1);
    } else return 0;
    int64_t days = 0;
    for (int y = 1970; y < year; ++y)
        days += 365 + (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
    for (int m = 1; m < month; ++m)
        days += days_in_month[m - 1] + (m == 2 && leap);
    days += day - 1;
    int64_t result = (((days * 24 + hour) * 60 + minute - offset) * 60 + second) * 1000 + ms;
    return result > 0 ? (uint64_t)result : 0;
}

const char* motion_label(Motion motion) {
    switch (motion) {
        case Motion::Moving: return "UNDERWAY";
        case Motion::Stationary: return "STATIONARY";
        case Motion::Unknown: return "UNKNOWN";
        default: return "UNCONFIRMED";
    }
}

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
    t.report_second = 60;
}

void TargetStore::reset_motion(Target& t) {
    t.motion = Motion::Unconfirmed;
    t.candidate = Motion::Unconfirmed;
    t.confirmations = 0;
    t.has_speed_time = false;
    t.speed_timestamp = 0;
    t.speed_source[0] = '\0';
    t.report_second = 60;
}

void TargetStore::reset_stream_motion() {
    for (size_t i = 0; i < capacity_; ++i)
        if (slots_[i].mmsi && !slots_[i].snapshot) reset_motion(slots_[i]);
    ++revision_;
}

void TargetStore::observe_speed(Target& t, float sog, uint32_t now) {
    if (t.has_speed_time && now - t.speed_ms >= LOST_AFTER_MS) reset_motion(t);
    t.has_speed_time = true;
    t.speed_ms = now;
    if (!isfinite(sog) || sog < 0) {
        t.motion = Motion::Unknown;
        t.candidate = Motion::Unconfirmed;
        t.confirmations = 0;
        return;
    }
    if (sog > IMMEDIATE_MOVING_ABOVE_KN) {
        t.motion = t.candidate = Motion::Moving;
        t.confirmations = 2;
        return;
    }
    Motion next = sog > MOVING_ABOVE_KN ? Motion::Moving
                : sog <= STATIONARY_MAX_KN ? Motion::Stationary : Motion::Unconfirmed;
    if (next == Motion::Unconfirmed) {
        t.confirmations = 0;
        t.candidate = next;
        return;
    }
    if (next != t.candidate) {
        t.candidate = next;
        t.confirmations = 0;
    }
    if (t.confirmations < 2) ++t.confirmations;
    if (t.confirmations == 2) t.motion = next;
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
                                  uint32_t now, float own_lat, float own_lon, bool snapshot,
                                  uint8_t report_second) {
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
    auto same = [](float a, float b) { return a == b || (isnan(a) && isnan(b)); };
    bool duplicate = !snapshot && t->has_speed_time && report_second < 60
                  && report_second == t->report_second && now - t->speed_ms < 60000
                  && same(lat, t->lat) && same(lon, t->lon)
                  && same(cog, t->cog) && same(sog, t->sog);
    if (t->snapshot != snapshot) reset_motion(*t);
    if (!snapshot && !duplicate) {
        observe_speed(*t, sog, now);
        t->report_second = report_second;
    }
    t->lat = lat;
    t->lon = lon;
    t->cog = cog;
    t->sog = isfinite(sog) && sog >= 0 ? sog : NAN;
    t->has_position = true;
    t->snapshot = snapshot;
    t->position_ms = t->seen_ms = now;
    ++revision_;
    return true;
}

void TargetStore::begin_snapshot() {
    for (size_t i = 0; i < capacity_; ++i) slots_[i].snapshot_seen = false;
}

bool TargetStore::update_snapshot(const char* key, float lat, float lon, float cog, float sog,
                                  uint64_t stamp, const char* source, uint32_t now,
                                  float own_lat, float own_lon, const char* name) {
    if (!key || !key[0] || strlen(key) >= sizeof(Target::snapshot_key)
        || !source || strlen(source) >= sizeof(Target::speed_source)
        || !valid_position(lat, lon)) return false;
    Target* t = nullptr;
    for (size_t i = 0; i < capacity_; ++i) {
        if (slots_[i].mmsi && slots_[i].snapshot && strcmp(slots_[i].snapshot_key, key) == 0) {
            t = &slots_[i];
            break;
        }
    }
    uint32_t id = t ? t->mmsi : 0;
    const char prefix[] = "urn:mrn:imo:mmsi:";
    if (!id && strncmp(key, prefix, sizeof(prefix) - 1) == 0) {
        const char* number = key + sizeof(prefix) - 1;
        if (strlen(number) == 9 && strspn(number, "0123456789") == 9) {
            id = (uint32_t)strtoul(number, nullptr, 10);
            Target* stream = find(id);
            // A live native stream owns its observations and lifetime.
            if (stream && !stream->snapshot && stream->has_position
                && state(*stream, now) == State::Active) return true;
        }
    }
    if (!id) {
        do {
            if (++snapshot_id_ < 1000000000UL) snapshot_id_ = 1000000000UL;
        } while (find(snapshot_id_));
        id = snapshot_id_;
    }
    if (t && stamp && stamp <= t->speed_timestamp && strcmp(t->speed_source, source) == 0)
        sog = t->sog;
    if (!update_position(id, lat, lon, cog, sog, now, own_lat, own_lon, true)) return false;
    t = find(id);
    strcpy(t->snapshot_key, key);
    t->snapshot_seen = true;
    if (strcmp(t->speed_source, source) != 0) reset_motion(*t);
    if (stamp && stamp > t->speed_timestamp) {
        observe_speed(*t, sog, now);
        t->speed_timestamp = stamp;
        strcpy(t->speed_source, source);
    } else if (!stamp) {
        reset_motion(*t);
        if (!isfinite(sog) || sog < 0) t->motion = Motion::Unknown;
        else if (sog > IMMEDIATE_MOVING_ABOVE_KN) observe_speed(*t, sog, now);
    }
    if (name && name[0]) update_name(id, name, now);
    return true;
}

void TargetStore::end_snapshot() {
    for (size_t i = 0; i < capacity_; ++i) {
        Target& t = slots_[i];
        if (t.mmsi && t.snapshot && !t.snapshot_seen) {
            t.mmsi = 0;
            ++revision_;
        }
    }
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
