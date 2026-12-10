#pragma once
// AIS target table shared by the NMEA0183, NMEA 2000 and Signal K sources.
// Plain C++ (no Arduino/LVGL) so it can be tested on the host; the caller
// supplies the slot storage, the clock and the lock.

#include <stddef.h>
#include <stdint.h>

namespace ais {

// Moored and Class B vessels report every 3 minutes, so a target is only
// shown as lost after two missed reports and removed after ten minutes.
constexpr uint32_t LOST_AFTER_MS   = 6UL * 60UL * 1000UL;
constexpr uint32_t REMOVE_AFTER_MS = 10UL * 60UL * 1000UL;

enum class Motion : uint8_t { Unconfirmed, Unknown, Stationary, Moving };
constexpr float MOVING_ABOVE_KN = 0.3f;
constexpr float STATIONARY_MAX_KN = 0.2f;
constexpr float IMMEDIATE_MOVING_ABOVE_KN = 0.5f;

// Signal K uses RFC3339 timestamps and SI speeds, regardless of display units.
uint64_t observation_time_ms(const char* timestamp); // 0 if unavailable/invalid
float speed_knots(float metres_per_second);
const char* motion_label(Motion motion);

// "Hide stationary vessels" leaves vessels confirmed stationary (blue) off the
// radar, also once they are lost, so moored boats don't crowd out moving ones.
// Unconfirmed and unknown (grey) vessels might be moving and stay on it.
inline bool hidden_as_stationary(Motion motion, bool hide_stationary) {
    return hide_stationary && motion == Motion::Stationary;
}

struct Target {
    uint32_t mmsi;          // 0 = free slot
    uint32_t position_ms;   // time of the last position report
    uint32_t seen_ms;       // time of the last report of any kind
    float lat, lon;         // degrees
    float cog;              // degrees true, NAN if unknown
    float sog;              // knots, NAN if unknown
    bool  has_position;
    bool  snapshot;         // Signal K controls the lifetime of snapshot entries
    char  name[21];
    Motion motion;
    Motion candidate;
    uint8_t confirmations;
    uint8_t report_second;  // 60 = unavailable
    bool has_speed_time;
    uint32_t speed_ms;      // local time of the last fresh speed observation
    uint64_t speed_timestamp; // Signal K source time, not poll time
    char snapshot_key[128]; // full identity, never truncated
    char speed_source[96];
    bool snapshot_seen;
};

enum class State { Active, Lost, Expired };

class TargetStore {
public:
    TargetStore(Target* slots, size_t capacity);

    void clear();

    // Store a position. When the table is full, entries without a position go
    // first, then the target furthest from own ship. If the
    // new target is itself the furthest, it is dropped. Returns false if dropped.
    bool update_position(uint32_t mmsi, float lat, float lon, float cog, float sog,
                         uint32_t now, float own_lat, float own_lon, bool snapshot = false,
                         uint8_t report_second = 60);

    void begin_snapshot();
    bool update_snapshot(const char* key, float lat, float lon, float cog, float sog,
                         uint64_t speed_timestamp, const char* speed_source, uint32_t now,
                         float own_lat, float own_lon, const char* name);
    void end_snapshot();
    void reset_stream_motion();

    // Store a name. A name for an unknown vessel never displaces a target
    // that has a position.
    bool update_name(uint32_t mmsi, const char* name, uint32_t now);

    // Free expired slots. Returns true if anything was removed.
    bool prune(uint32_t now);

    State state(const Target& t, uint32_t now) const;

    size_t capacity() const { return capacity_; }
    const Target& at(size_t i) const { return slots_[i]; }
    size_t count() const;
    // Changes on every update so a display can tell when to redraw.
    uint32_t revision() const { return revision_; }

private:
    Target* find(uint32_t mmsi);
    Target* free_slot();
    Target* oldest_without_position();
    bool expired(const Target& t, uint32_t now) const;
    void reset(Target& t, uint32_t mmsi);
    void observe_speed(Target& t, float sog, uint32_t now);
    void reset_motion(Target& t);

    Target* slots_;
    size_t  capacity_;
    uint32_t revision_ = 0;
    uint32_t snapshot_id_ = 1000000000UL;
};

}  // namespace ais
