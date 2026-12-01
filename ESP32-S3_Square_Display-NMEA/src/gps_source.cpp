#include "gps_source.h"

#include <cmath>

namespace gps_source {

constexpr uint32_t Arbiter::FreshMs;
constexpr uint32_t Arbiter::FallbackMs;
constexpr uint32_t Arbiter::RecoverySpacingMs;

namespace {
uint32_t elapsed(uint32_t now, uint32_t then) { return now - then; }
const uint32_t HalfRange = uint32_t(1) << 31;
bool at_or_after(uint32_t value, uint32_t previous) {
    return elapsed(value, previous) < HalfRange;
}

template <typename T>
void forget_old_order(const T& field, bool& seen, uint32_t now) {
    if (seen && elapsed(now, field.timestamp) >= HalfRange) seen = false;
}

template <typename T>
void expire(T& field, uint32_t now) {
    if (field.valid && elapsed(now, field.timestamp) > Arbiter::FreshMs)
        field.valid = false;
}
}

void Arbiter::set_enabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (enabled_ != enabled) {
        enabled_ = enabled;
        if (!enabled) local_ = Data{};
        in_fallback_ = false;
        recovery_count_ = 0;
    }
}

void Arbiter::set_policy(Policy policy) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (policy_ != policy) {
        policy_ = policy;
        in_fallback_ = false;
        recovery_count_ = 0;
    }
}

Arbiter::Data* Arbiter::data(Source source) {
    if (source == Source::Primary) return &primary_;
    if (source == Source::Local && enabled_) return &local_;
    return nullptr;
}

Number* Arbiter::number(Data& d, Field field) {
    switch (field) {
        case Field::Altitude: return &d.altitude;
        case Field::Satellites: return &d.satellites;
        case Field::Hdop: return &d.hdop;
        case Field::Speed: return &d.speed;
        case Field::Course: return &d.course;
    }
    return nullptr;
}

uint32_t Arbiter::processing_time(uint32_t now) {
    if (!clock_seen_ || at_or_after(now, clock_)) {
        clock_seen_ = true;
        clock_ = now;
    }
    return clock_;
}

void Arbiter::advance(uint32_t now) {
    if (primary_seen_ && !fallback_ready_ &&
        elapsed(now, last_primary_) >= FallbackMs)
        fallback_ready_ = true;
    if (recovery_count_ && elapsed(now, recovery_time_) > FreshMs)
        recovery_count_ = 0;
    Data* sources[] = {&primary_, &local_};
    for (Data* d : sources) {
        forget_old_order(d->position, d->position_seen, now);
        Number* fields[] = {&d->altitude, &d->satellites, &d->hdop,
                            &d->speed, &d->course};
        for (unsigned i = 0; i < 5; ++i)
            forget_old_order(*fields[i], d->field_seen[i], now);
        forget_old_order(d->utc, d->utc_seen, now);
        expire(d->position, now);
        expire(d->altitude, now);
        expire(d->satellites, now);
        expire(d->hdop, now);
        expire(d->speed, now);
        expire(d->course, now);
        expire(d->utc, now);
    }
}

Source Arbiter::select(uint32_t now) {
    advance(now);
    if (!enabled_) return primary_.position.valid ? Source::Primary : Source::None;
    if (policy_ == Policy::LocalOnly)
        return local_.position.valid ? Source::Local : Source::None;
    if (in_fallback_) {
        if (recovery_count_ >= 3 && primary_.position.valid) {
            in_fallback_ = false;
            recovery_count_ = 0;
            return Source::Primary;
        }
        return local_.position.valid ? Source::Local : Source::None;
    }
    if (primary_.position.valid) return Source::Primary;
    if (local_.position.valid && (!primary_seen_ || fallback_ready_)) {
        in_fallback_ = true;
        recovery_count_ = 0;
        return Source::Local;
    }
    return Source::None;
}

void Arbiter::position(Source source, double latitude, double longitude,
                       uint32_t event_ms, uint32_t now_ms,
                       bool epoch_valid, uint32_t epoch) {
    std::lock_guard<std::mutex> lock(mutex_);
    uint32_t now = processing_time(now_ms);
    select(now);
    Data* d = data(source);
    if (!d || !at_or_after(now, event_ms) ||
        (d->position_seen && !at_or_after(event_ms, d->position.timestamp)))
        return;
    d->position_seen = true;
    d->position.timestamp = event_ms;
    if (!std::isfinite(latitude) || !std::isfinite(longitude) ||
        latitude < -90 || latitude > 90 || longitude < -180 || longitude > 180) {
        d->position.valid = false;
        if (source == Source::Primary) recovery_count_ = 0;
        select(now);
        return;
    }
    d->position.latitude = latitude;
    d->position.longitude = longitude;
    d->position.valid = true;
    if (source == Source::Primary) {
        primary_seen_ = true;
        last_primary_ = event_ms;
        fallback_ready_ = false;
        if (in_fallback_) {
            if (!recovery_count_) {
                recovery_count_ = 1;
                recovery_time_ = event_ms;
                recovery_epoch_valid_ = epoch_valid;
                recovery_epoch_ = epoch;
            } else if (elapsed(event_ms, recovery_time_) >= RecoverySpacingMs &&
                       !(epoch_valid && recovery_epoch_valid_ && epoch == recovery_epoch_)) {
                ++recovery_count_;
                recovery_time_ = event_ms;
                recovery_epoch_valid_ = epoch_valid;
                recovery_epoch_ = epoch;
            }
        }
    }
    select(now);
}

void Arbiter::invalid_fix(Source source, uint32_t event_ms, uint32_t now_ms) {
    position(source, NAN, NAN, event_ms, now_ms);
}

void Arbiter::write_field(Source source, Field f, double value, bool valid,
                          uint32_t event_ms, uint32_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    uint32_t now = processing_time(now_ms);
    select(now);
    Data* d = data(source);
    Number* n = d ? number(*d, f) : nullptr;
    if (!n || !at_or_after(now, event_ms)) return;
    unsigned index = static_cast<unsigned>(f);
    if (d->field_seen[index] && !at_or_after(event_ms, n->timestamp)) return;
    d->field_seen[index] = true;
    n->value = value;
    n->timestamp = event_ms;
    n->valid = valid && std::isfinite(value);
    expire(*n, now);
}

void Arbiter::field(Source source, Field f, double value, uint32_t event_ms, uint32_t now_ms) {
    write_field(source, f, value, true, event_ms, now_ms);
}

void Arbiter::invalidate_field(Source source, Field f, uint32_t event_ms, uint32_t now_ms) {
    write_field(source, f, 0, false, event_ms, now_ms);
}

void Arbiter::write_utc(Source source, int64_t unix_ms, bool valid,
                        uint32_t event_ms, uint32_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    uint32_t now = processing_time(now_ms);
    select(now);
    Data* d = data(source);
    if (!d || !at_or_after(now, event_ms) ||
        (d->utc_seen && !at_or_after(event_ms, d->utc.timestamp))) return;
    d->utc_seen = true;
    d->utc.unix_ms = unix_ms;
    d->utc.timestamp = event_ms;
    d->utc.valid = valid;
    expire(d->utc, now);
}

void Arbiter::utc(Source source, int64_t unix_ms, uint32_t event_ms, uint32_t now_ms) {
    write_utc(source, unix_ms, true, event_ms, now_ms);
}

void Arbiter::invalidate_utc(Source source, uint32_t event_ms, uint32_t now_ms) {
    write_utc(source, 0, false, event_ms, now_ms);
}

Snapshot Arbiter::snapshot(uint32_t now) {
    std::lock_guard<std::mutex> lock(mutex_);
    Snapshot result;
    now = processing_time(now);
    result.source = select(now);
    result.waiting_for_fallback = result.source == Source::None && enabled_ &&
        policy_ == Policy::PrimaryWithLocalFallback && !in_fallback_ &&
        primary_seen_ && !fallback_ready_ && elapsed(now, last_primary_) > FreshMs;
    Data* d = data(result.source);
    if (d) {
        result.position = d->position;
        result.altitude = d->altitude;
        result.satellites = d->satellites;
        result.hdop = d->hdop;
        result.speed = d->speed;
        result.course = d->course;
        result.utc = d->utc;
    }
    return result;
}

} // namespace gps_source
