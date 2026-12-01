#pragma once
// Vessel selection and collision maths for the AIS info box.
// Plain C++ (no Arduino/LVGL) so it can be tested on the host.

#include <math.h>
#include <stddef.h>
#include <stdint.h>

namespace ais_select {

// Targets reporting more than this are drawn as moving.
constexpr float MOVING_KN = 0.2f;

inline bool is_moving(float sog_kn) { return isfinite(sog_kn) && sog_kn > MOVING_KN; }

// Closest point of approach. Positions are the target's offset from own ship
// in nautical miles (east, north); courses in degrees true, speeds in knots.
struct Cpa {
    bool  valid;      // false when a course or speed needed for the answer is unknown
    bool  closing;    // false when the target is not getting any closer
    float cpa_nm;     // closest distance; the current range when not closing
    float tcpa_min;   // minutes until CPA; 0 when not closing
};

// Below this speed a vessel's course does not matter (and is often missing).
constexpr float STILL_KN = 0.05f;

inline bool velocity(float cog_deg, float sog_kn, float* ve, float* vn) {
    if (!isfinite(sog_kn)) return false;
    if (sog_kn < STILL_KN) { *ve = *vn = 0.0f; return true; }
    if (!isfinite(cog_deg)) return false;
    float r = cog_deg * 0.017453293f;
    *ve = sog_kn * sinf(r);
    *vn = sog_kn * cosf(r);
    return true;
}

inline Cpa cpa_tcpa(float east_nm, float north_nm, float own_cog, float own_sog,
                    float tgt_cog, float tgt_sog) {
    Cpa out = {false, false, sqrtf(east_nm * east_nm + north_nm * north_nm), 0.0f};
    float oe, on, te, tn;
    if (!velocity(own_cog, own_sog, &oe, &on) || !velocity(tgt_cog, tgt_sog, &te, &tn))
        return out;
    out.valid = true;
    float ve = te - oe, vn = tn - on;
    float v2 = ve * ve + vn * vn;
    if (v2 < 1e-6f) return out;
    float t_h = -(east_nm * ve + north_nm * vn) / v2;
    if (t_h <= 0.0f) return out;
    float ce = east_nm + ve * t_h, cn = north_nm + vn * t_h;
    out.closing = true;
    out.cpa_nm = sqrtf(ce * ce + cn * cn);
    out.tcpa_min = t_h * 60.0f;
    return out;
}

// A target drawn on the radar, in screen pixels.
struct Plotted {
    uint32_t mmsi;
    int16_t  x, y;
    float    range_m;
    bool     moving, lost;
};

// Insertion sort, nearest first: the list is short and mostly sorted already.
inline void sort_by_range(Plotted* p, size_t n) {
    for (size_t i = 1; i < n; ++i) {
        Plotted v = p[i];
        size_t j = i;
        for (; j > 0 && p[j - 1].range_m > v.range_m; --j) p[j] = p[j - 1];
        p[j] = v;
    }
}

inline int find(const Plotted* p, size_t n, uint32_t mmsi) {
    for (size_t i = 0; i < n; ++i)
        if (p[i].mmsi == mmsi) return (int)i;
    return -1;
}

// Nearest moving vessel, otherwise the nearest one. -1 when the list is empty.
inline int default_pick(const Plotted* p, size_t n) {
    int best = -1;
    for (size_t i = 0; i < n; ++i) {
        if (!p[i].moving || p[i].lost) continue;
        if (best < 0 || p[i].range_m < p[best].range_m) best = (int)i;
    }
    if (best >= 0) return best;
    for (size_t i = 0; i < n; ++i)
        if (best < 0 || p[i].range_m < p[best].range_m) best = (int)i;
    return best;
}

// Step through a range-sorted list, wrapping at the ends.
inline int step(int cur, size_t n, int dir) {
    if (n == 0) return -1;
    if (cur < 0) return dir < 0 ? (int)n - 1 : 0;
    return (int)((cur + (dir < 0 ? (int)n - 1 : 1)) % (int)n);
}

// When the selected vessel is gone, pick the one whose range is closest to
// where it was last seen.
inline int replacement(const Plotted* p, size_t n, float last_range_m) {
    int best = -1;
    float best_d = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        float d = fabsf(p[i].range_m - last_range_m);
        if (best < 0 || d < best_d) { best = (int)i; best_d = d; }
    }
    return best;
}

// Nearest plotted vessel within radius_px of a tap, or -1.
inline int hit_test(const Plotted* p, size_t n, int x, int y, int radius_px) {
    int best = -1;
    long best_d2 = (long)radius_px * radius_px;
    for (size_t i = 0; i < n; ++i) {
        long dx = p[i].x - x, dy = p[i].y - y;
        long d2 = dx * dx + dy * dy;
        if (d2 <= best_d2) { best = (int)i; best_d2 = d2; }
    }
    return best;
}

}  // namespace ais_select
