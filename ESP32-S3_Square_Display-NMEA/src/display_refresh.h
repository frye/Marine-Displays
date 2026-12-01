#pragma once

#include <math.h>
#include <stdint.h>

namespace display_refresh {

class Gate {
public:
    bool due(uint32_t now) const { return !started_ || uint32_t(now - last_ms_) >= 200; }
    void commit(uint32_t now) { last_ms_ = now; started_ = true; }

private:
    uint32_t last_ms_ = 0;
    bool started_ = false;
};

inline bool changed(float a, float b) {
    return !(a == b || (isnan(a) && isnan(b)));
}

inline bool angle_changed(float a, float b) {
    if (!isfinite(a) || !isfinite(b)) return changed(a, b);
    return fabsf(remainderf(a - b, 360.0f)) > 0.5f;
}

struct AisPlot {
    float lat, lon, heading;
    int range;

    bool differs(const AisPlot& previous) const {
        return changed(lat, previous.lat) || changed(lon, previous.lon)
            || angle_changed(heading, previous.heading) || range != previous.range;
    }
};

// Own COG/SOG used by the AIS info box for CPA/TCPA. Not part of AisPlot
// because they don't move anything on the head-up radar.
struct OwnVelocity {
    float cog, sog;

    bool differs(const OwnVelocity& previous) const {
        return angle_changed(cog, previous.cog) || changed(sog, previous.sog);
    }
};

struct AnchorPlot {
    float lat, lon, cog, anchor_lat, anchor_lon, radius;
    bool armed;
    uint32_t track_ms;
    uint16_t track_count;

    bool differs(const AnchorPlot& previous) const {
        return changed(lat, previous.lat) || changed(lon, previous.lon)
            || angle_changed(cog, previous.cog)
            || changed(anchor_lat, previous.anchor_lat)
            || changed(anchor_lon, previous.anchor_lon)
            || radius != previous.radius || armed != previous.armed
            || track_ms != previous.track_ms || track_count != previous.track_count;
    }
};

} // namespace display_refresh
