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
                         uint32_t now, float own_lat, float own_lon, bool snapshot = false);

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

    Target* slots_;
    size_t  capacity_;
    uint32_t revision_ = 0;
};

}  // namespace ais
